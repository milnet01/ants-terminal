// ANTS-1677 claudeintegration piece 7/9 — the roadmap and store tool descriptors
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
                        "Append a new bullet to ROADMAP.md, or flip "
                        "the status of an existing bullet on either "
                        "a GFM-task-list or Ants-v1 emoji-status "
                        "roadmap (auto-detected; ANTS-1441). Mode "
                        "picked by `op` (default \"append\"). "
                        "op:\"append\" (ANTS-1424) — allocates the "
                        "next stable ID from .roadmap-counter, "
                        "formats the bullet per the project's "
                        "roadmap-format spec, and inserts at the end "
                        "of `section` (slug from roadmap_query). "
                        "Required: caller_cwd, section, status "
                        "(planned/in-progress/shipped/considered/dropped), "
                        "headline, kind, source. Optional: body, "
                        "layman, lanes[], id_hint, id_prefix, dry_run. "
                        "ID prefix (ANTS-2076): counter IDs render as "
                        "[<PREFIX>-NNNN]; the prefix is sniffed from "
                        "existing IDs, else derived from caller_cwd's "
                        "leaf directory (first 4 id characters, uppercased; "
                        "DOOM_Ants → DOOM) — pass `id_prefix` to pin it "
                        "on a fresh roadmap. `dry_run:true` (ANTS-2077) "
                        "previews the id + bullet without writing. "
                        "Slugs / IDs are case-sensitive (off-case → "
                        "bad_case with the canonical form). ANTS-2043 — the "
                        "success envelope carries a non-blocking "
                        "`possible_duplicates:[{id, headline, score}]` "
                        "advisory (score 100 = exact normalised-headline "
                        "match, 60-99 = token overlap) when the new "
                        "headline resembles an existing bullet; the "
                        "bullet is still appended (append_batch attaches "
                        "it per accepted bullet as "
                        "`[{bullet_index, id, candidates[]}]`). "
                        // ANTS-4605 — declared, not fixed. The user
                        // settled the disposition 2026-08-21: a project
                        // is imported into the store and its ROADMAP.md
                        // is REGENERATED from it, so a mixed file is
                        // transient and appending ants-v1 is the
                        // direction of travel. What was missing was any
                        // statement that it happens at all.
                        "DIALECT (ANTS-4605): append always writes an "
                        "ants-v1 emoji bullet, whatever dialect the file "
                        "is in — so appending to a github-task-list "
                        "roadmap leaves it MIXED, and nothing warns. "
                        "That is the direction of travel, not a defect: "
                        "the store re-renders the file in one dialect. "
                        "op:\"flip\" does NOT do this — it applies per "
                        "the bullet's own format (ANTS-3565), so a flip "
                        "never converts a bullet. See roadmap-format.md "
                        "§ 3.10.2. ANTS-4606 — this verb SPELLS that "
                        "dialect `gfm`, where roadmap_query spells the "
                        "same one `github-task-list`. One format, two "
                        "vocabularies, so a caller comparing the two "
                        "envelopes reads a disagreement that is not one. "
                        "Both stand deliberately: unifying them would "
                        "silently break any caller already keying on "
                        "either, and the store is machine-global, so that "
                        "caller may be another project's session. Map both "
                        "spellings; never compare by string equality "
                        "across the two verbs. "
                        "op:\"flip\" (ANTS-1428) — flips a bullet's "
                        "status; injects an Obsidian-style "
                        "`^prefix-NNNN` anchor on first touch as the "
                        "durable handle. Required: caller_cwd, "
                        "to_status, and one of (id | anchor | "
                        "headline). Optional: prefix_hint, and `note` "
                        "to append a resolution line while flipping in "
                        "one call (ANTS-1793). "
                        "op:\"annotate\" (ANTS-1717) — appends `note` "
                        "to a located bullet's body and leaves status "
                        "unchanged (no flip, no anchor); for recording "
                        "partial progress on a still-open item. "
                        "Required: caller_cwd, note, and one of (id | "
                        "anchor | headline); rejects to_status with "
                        "bad_op_combo. Refusal codes: "
                        "bullet_not_found, bullet_ambiguous, "
                        "anchor_unsafe_context, bad_op_combo, "
                        "missing_field, unrecognised_format. Returns "
                        "{ok, id?, file, line, bytes_written, "
                        "note_appended?, note_line?, ...op-specific} "
                        "or {ok:false, error, code}. "
                        "NESTED SUB-BULLETS (ANTS-3403): flip/flip_batch/"
                        "annotate locators resolve TOP-LEVEL bullets only. "
                        "A multi-phase epic that tracks phases as nested "
                        "list items inside a narrator bullet's body "
                        "(`  - ✅ **Phase B — …**`) is out of scope — the "
                        "walker does not descend into a bullet's body, so a "
                        "per-phase flip returns bullet_not_found. Edit "
                        "ROADMAP.md directly to tick a nested phase line. "
                        "PASS-HEADINGS (ANTS-2126): on a `#### Pass N.M` "
                        "heading roadmap (RetroDB-style; reader synthesises "
                        "`PASS-N-M[-SUB]` ids), append/append_batch/flip/"
                        "flip_batch/annotate now WRITE instead of refusing "
                        "format_mismatch. FOUR ops still refuse on a "
                        "MARKDOWN one, with `unsupported_format`: "
                        "create_section, amend_body, amend_headline and "
                        "set_body — the last three because a pass-headings "
                        "roadmap stores bodies under its headings rather than "
                        "as indented continuation lines, so the body writer "
                        "refuses rather than mis-edit (ANTS-4863; the "
                        "description said only create_section refused, and "
                        "amend_body is the one concrete instance "
                        "mcp-tools.md § 6a gives of an unwritable route). On a "
                        "STORE-BACKED project those three take the store "
                        "route, which returns before this gate, so they write "
                        "there. op:\"append\" needs a `pass` arg "
                        "(e.g. \"43.5\" or \"43.5.B\", validated "
                        "^\\d+\\.\\d+(?:\\.[A-Za-z][A-Za-z0-9]*)?$); status "
                        "is required, kind/source/lanes/layman are ignored, "
                        "and .roadmap-counter is never touched. Flip/annotate "
                        "locate by the `PASS-N-M` id (from roadmap_query) or "
                        "`headline`; a missing required arg is `bad_args`. A "
                        "stray `pass` on a GFM/ants-v1 roadmap is ignored. "
                        "SIZE NOTE (ANTS-1853): keep op:\"append\" "
                        "calls small. Large multi-paragraph `body` "
                        "payloads (many embedded newlines/quotes) are "
                        "intermittently dropped in transit by the "
                        "tool-call transport — the arguments arrive "
                        "empty and the call refuses with "
                        "arguments_empty (NOT an Ants bug; the data "
                        "never reaches the server). Small bodies are "
                        "reliable. For a long entry, prefer a concise "
                        "`body` (≲1–2 short paragraphs) or write the "
                        "prose with the Edit tool directly into "
                        "ROADMAP.md. If a call refuses with "
                        "arguments_empty, just resend it. "
                        // ANTS-4465 / ANTS-4462 — the whole account, here
                        // rather than in the wire description, which INV-5
                        // caps at 800 B.
                        "MIGRATED PROJECT — what the re-render owns. Every op "
                        "re-renders the WHOLE file from the store, so ANY byte "
                        "the store does not model is reverted: the preamble "
                        "above the first heading is the sharpest case, since "
                        "no verb writes it and a hand-edit there is the only "
                        "way to change it. op:\"amend_headline\" refuses on a "
                        "migrated project for this reason and is an INSTANCE "
                        "of the rule, not a headline-only quirk. The write no "
                        "longer does it silently (ANTS-4462): it renders the "
                        "store as it stood BEFORE the mutation, diffs that "
                        "against the file, and reports "
                        "`publish_overwrote_file_text` (bool; it cannot tell "
                        "a hand edit from a stale render) plus "
                        "`discarded_edit_lines` on the true arm — "
                        "`would_discard_*` on a dry run, per ANTS-4463's tense "
                        "rule. ABSENT means nothing measured the file, which "
                        "is not the same as clean. ANTS-4729 — the BOOL asks "
                        "whether the publish overwrote content the FILE held, "
                        "so it is computed from the file's own classified "
                        "lines. A line the RENDER adds and the file lacked — "
                        "the format marker, on a project rendered before that "
                        "marker existed — is an addition, never a discard, and "
                        "no longer fires it. `discarded_edit_lines` keeps its "
                        "two-directional count. It reports and never "
                        "refuses, because one hand-edit would otherwise brick "
                        "every op on the project. Expect one true report per "
                        "project on the FIRST write after a migration: the "
                        "file still carries the author's bytes wherever the "
                        "store keeps a canonical form (a table separator, "
                        "ANTS-3832), and that publish really does overwrite "
                        "them. ANTS-4615 — the total alone could not be acted "
                        "on: one measured report of 84 was 24 bullets restyled "
                        "into the canonical id form plus ONE sentence that no "
                        "longer existed anywhere, and a number mixing those "
                        "trains you to wave the flag through. The true arm now "
                        "also carries `discarded_restyled_lines` (text "
                        "survives, styling differs) and "
                        "`discarded_text_lines` (text does NOT survive — THIS "
                        "is the one to act on), plus `discarded_text[]` naming "
                        "the lost lines, capped at 20 with "
                        "`discarded_text_truncated`. ANTS-4695 — a third, "
                        "`discarded_repunctuated_lines`, rides the same arm "
                        "when present: a file line differing from the render "
                        "ONLY in terminal punctuation. It is neither of the "
                        "other two, and it used to score as restyling because "
                        "the content key ignores punctuation entirely — so a "
                        "project whose Layman lines were hand-authored with "
                        "periods saw all of them change while "
                        "`discarded_text_lines` read 0, which is the field a "
                        "caller checks before allowing the overwrite. "
                        "ANTS-4957 — `discard_reason` names the worst at "
                        "stake: text_lost | structure | punctuation | "
                        "restyle_only (a stale render, safe to overwrite). "
                        "ANTS-4965 — likewise `discarded_structure_lines`: a "
                        "line differing ONLY in whitespace, i.e. an indent or "
                        "aligned column the render flattens. The "
                        "counters classify "
                        "the FILE's lines and so do not sum to the total, "
                        "which also counts lines the render restores that the "
                        "file had deleted. Nothing is suppressed: an "
                        "unclassifiable line counts as TEXT, because "
                        "over-reporting loss costs a look and under-reporting "
                        "hides data loss. ANTS-4947 — on the LOST arm the "
                        "overwritten file is COPIED first and "
                        "`discarded_backup_paths[]` names the copies, outside "
                        "the project so they never dirty git status. A lost "
                        "line is text the render reproduces in no styling, so "
                        "the file was its only copy and the capped echo above "
                        "was all a caller had to retype from. Restyled and "
                        "repunctuated drift keeps nothing: that text survives "
                        "in the render. No dry-run twin — a preview overwrites "
                        "nothing, so there is no copy to name. "
                        "op:\"replace_text\" (ANTS-5760) — replaces EVERY "
                        "exact occurrence of `old_text` with `new_text` in "
                        "every stored item body, in one commit. `section` "
                        "limits it to that section and its sub-sections; "
                        "`status` to items with that status. The match is "
                        "case-sensitive and not wrap-tolerant: a phrase "
                        "split across a hard wrap is not matched. Store-only. "
                        "Reply: `amended[]` {id, hits}, `amended_count`, "
                        "`replacements`. Refuses body_match_not_found when "
                        "nothing in scope matches, and too_many_matches above "
                        "500 items. Run it with dry_run:true first: the "
                        "preview lists every item it would change.");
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
                        // ANTS-4385 — this used to say "from `roadmap_query`'s
                        // section echo". No field or mode is called that, so a
                        // caller searching the schema for "echo" found nothing
                        // and concluded the route did not exist — which is
                        // exactly what happened, costing one false finding and
                        // its retraction. Name the mode.
                        "Slug of a ## or ### heading "
                        "(e.g. \"performance-2\"). On append and append_batch "
                        "the heading's own text works too (ANTS-7928). "
                        "ANTS-4556 / ANTS-4591 — an "
                        "unknown slug does not just refuse: the envelope "
                        "carries `candidates[]`, the closest slugs ranked by "
                        "the shared ranker (capped at 10), plus "
                        "`sections_total` so an EMPTY list is readable as "
                        "\"no near miss\" rather than \"no sections\". Read "
                        "it before reaching for a section_index round-trip. "
                        "It is a HINT and the write still refuses — guessing "
                        "which section was meant is how a composed body lands "
                        "in the wrong one. A pure case mismatch still wins as "
                        "bad_case with `canonical_slug`. Get valid slugs from "
                        "`roadmap_query` mode:\"section_index\". New "
                        "bullet appends at the end of this section. Under "
                        "op:\"replace_text\" it limits the edit to this "
                        "section and its sub-sections (ANTS-5760).");

                    QJsonObject statusProp;
                    statusProp["type"] = "string";
                    // The lifecycle statuses (ANTS-6907: from
                    // RoadmapParse::kStatuses), shared by `status`,
                    // `to_status` and locators[].to_status.
                    QJsonArray lifecycleEnum;
                    for (const auto &st : RoadmapParse::kStatuses)
                        lifecycleEnum.append(QLatin1String(st.word));
                    statusProp["enum"] = lifecycleEnum;
                    statusProp["description"] = QStringLiteral(
                        "Lifecycle status. Mapped to 📋/🚧/✅/💭/🚫 "
                        "emoji by the verb. `dropped` (🚫) is closed, "
                        "deliberately not done. Under op:\"append_batch\" the "
                        "call-level value is the fallback for any bullet "
                        "that carries none, as `pass` is (ANTS-4982). Under "
                        "op:\"replace_text\" it limits the edit to items "
                        "with this status (ANTS-5760).");

                    QJsonObject headlineProp;
                    headlineProp["type"]      = "string";
                    headlineProp["maxLength"] = 200;
                    headlineProp["description"] = QStringLiteral(
                        "One-line bold headline ending in a period "
                        "(per roadmap-format.md § 3.5).");

                    QJsonObject kindProp;
                    kindProp["type"] = "string";
                    QJsonArray kindEnum;
                    kindEnum.append("implement");
                    kindEnum.append("fix");
                    kindEnum.append("audit-fix");
                    kindEnum.append("review-fix");
                    kindEnum.append("doc");
                    kindEnum.append("doc-fix");
                    kindEnum.append("refactor");
                    kindEnum.append("test");
                    kindEnum.append("chore");
                    kindEnum.append("release");
                    kindEnum.append("perf");
                    kindEnum.append("security");
                    kindEnum.append("feature");
                    kindEnum.append("enhancement");
                    kindEnum.append("investigate");
                    kindEnum.append("research");
                    kindEnum.append("accessibility");
                    kindEnum.append("optimize");
                    kindEnum.append("package");
                    kindEnum.append("marketing");
                    kindEnum.append("ux");
                    kindProp["enum"] = kindEnum;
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
                        "Optional one-sentence summary for non-"
                        "technical readers. Renders on the card face "
                        "in the Roadmap dialog (ANTS-1154).");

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
                        "evidence this item. Emitted as an `Evidence: "
                        "path1, path2` line and echoed by roadmap_query "
                        "as an `evidence` array so a later session can "
                        "re-locate the files. Commas/newlines inside a "
                        "path are folded to spaces. PATHS, not prose "
                        "(roadmap-format 3.5): the field is comma-split, so "
                        "a sentence written here is stored as several "
                        "fragments rather than as what you wrote — one "
                        "measured bullet holds `96`, `000 mutants across all "
                        "twelve parsers under ASan+UBSan` and `clean`. "
                        "ANTS-4527 — an element that is neither separator- "
                        "nor extension-shaped is reported back as an "
                        "`evidence_not_path_shaped` entry in the envelope's "
                        "`warnings` array. It is an ADVISORY on a successful "
                        "write, never a refusal, and it fires on the store "
                        "and markdown paths alike. Put the explanation in "
                        "`body` and leave this for paths.");

                    QJsonObject idHintProp;
                    idHintProp["type"]    = "integer";
                    idHintProp["minimum"] = 1;
                    idHintProp["description"] = QStringLiteral(
                        "Optional explicit ID under op:\"append\". "
                        "Must exceed the current .roadmap-counter "
                        "value or returns code=id_taken. Not accepted "
                        "under op:\"flip\" (bad_op_combo).");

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
                        "Verb mode. Default \"append\" (ANTS-1424). "
                        "\"set_intro\" (ANTS-4949) replaces a section's intro "
                        "prose: `section` + `new_text`, stored verbatim, "
                        "no `#` to `###` headings (`####` and deeper are "
                        "intro text). \"amend_intro\" (ANTS-5373) replaces "
                        "one unique `old_text` inside that intro with "
                        "`new_text`. \"set_preamble\" (ANTS-4968) replaces "
                        "the roadmap's title and preamble: `new_text` only, "
                        "one `# ` title line allowed; the render adds the "
                        "format marker and generated-file notice, so omit "
                        "them; \"amend_preamble\" replaces one unique "
                        "`old_text` in it. All four store-only, "
                        "dry_run previewable (echoing previous_intro), and "
                        "echo replaced_intro_chars (on amend_intro, the "
                        "matched old_text only). "
                        "\"rotate_minor\" (ANTS-4070, store-only) moves every "
                        "section of a closed `minor` (\"0.7\") into "
                        "docs/roadmap/<minor>.md; it refuses minor_not_closed "
                        "while one holds an open item. Run it on a minor or "
                        "major bump only, as the bump recipe does; a minor "
                        "with nothing open may still be the current one. "
                        "Given `phase` (\"P02\") instead (ANTS-4073), it "
                        "moves a closed phase block to docs/roadmap/<phase>.md; "
                        "an open item refuses section_not_closed, and the "
                        "highest-numbered phase stays (bad_args). "
                        "\"archive_section\" (ANTS-6737, store-only) moves "
                        "a closed `section` naming no version to "
                        "docs/roadmap/unversioned.md; an open item refuses "
                        "section_not_closed. "
                        "\"retitle_section\" (store-only) renames `section` to "
                        "`title` and returns its new `slug`; a clash refuses "
                        "bad_args. "
                        "\"link\" / \"unlink\" (ANTS-4079, store-only) write or "
                        "remove relationship rows from `id` to each of `targets`, "
                        "of one `type`; roadmap_query id: reads them back as "
                        "`links`. A same-type cycle refuses link_cycle naming it "
                        "in `cycle`; a repeat lands in `unchanged`. A flip to "
                        "shipped refuses open_parts while a part split from the "
                        "item is open; an open blocker adds `blocked_by_open`. "
                        "\"delete_section\" (ANTS-4958, store-only) removes a section by "
                        "`section`, refusing section_not_empty while it files "
                        "an item; its intro and narration come back in the "
                        "reply. \"move_section\" (store-only) moves `section` and its "
                        "subsections after `after_section` or before "
                        "`before_section`. "
                        "\"amend_field\" (ANTS-4667) writes ONE TRAILER "
                        "COLUMN after creation — `id` + `field` "
                        "(layman|kind|source|lanes|evidence) + `value`, "
                        "dry_run previewable. It is not a mode of "
                        "amend_body and takes no old_text: the trailer "
                        "lines are COMPOSED at render time from their own "
                        "columns (ANTS-4599), so they are not in the "
                        "stored body and amend_body cannot reach them — "
                        "while roadmap_query include_body:true RETURNS "
                        "them inside `body`, which is what made a caller "
                        "pass one back as old_text and get "
                        "body_match_not_found about a string it had just "
                        "read. Store-only (a markdown project keeps the "
                        "trailer line as body text; use amend_body there) "
                        "and id-only. Refuses field_shadowed_by_body when "
                        "the body declares that key at a line start, "
                        "because the declaration wins at render AND is "
                        "re-parsed into the column by the next body "
                        "write, so the column write would be invisible now "
                        "and reverted later. ANTS-4948 — `field:\"section\"` "
                        "MOVES the item: `value` is the destination slug, "
                        "and `locators[]` of {id} moves several in one "
                        "render. "
                        "\"render\" (ANTS-4614) PUBLISHES the store to "
                        "ROADMAP.md with NO semantic change — no locator, no "
                        "arguments, nothing written to the store. It exists "
                        "because roadmap_migrate honestly reports "
                        "markdown_rewritten:false and nothing owned the doing "
                        "half: the canonical re-render landed only on the next "
                        "unrelated write, so a wanted normalisation (two id "
                        "dialects in one file, say) sat undelivered and the "
                        "only route was to invent a semantic write purely as a "
                        "render trigger, polluting the roadmap with a bullet "
                        "nobody wanted. It also makes a migration verifiable "
                        "from the repo side, where a clean `git status` was "
                        "otherwise indistinguishable from the migration never "
                        "having run. Idempotent, `dry_run` previewable, and it "
                        "runs every gate the semantic ops run (the Layman "
                        "gate, ANTS-4141's divergence guard) because those "
                        "live in the shared write sequence. Reports "
                        "files_written / items_rendered / bytes_written plus "
                        "the ANTS-4462 drift fields; a dry run's "
                        "`would_change` says whether any bytes would change "
                        "(ANTS-5283). Store-backed projects "
                        "only: on a markdown project the file already IS the "
                        "source of truth, so it refuses "
                        "`project_not_registered` rather than pretending. "
                        "\"append_batch\" (ANTS-1879) appends N bullets "
                        "to one `section` in a single read + single "
                        "commit — pass `bullets[]` (each with the same "
                        "fields as op:\"append\"). Per-bullet validation "
                        "failures land in `skipped[]` while accepted "
                        "bullets still apply (semantic parity with "
                        "flip_batch). \"flip\" routes to the status-flip "
                        "path (ANTS-1428; works on GFM-task-list and "
                        "Ants-v1 emoji formats — ANTS-1441) and accepts "
                        "an optional `note` to append a resolution line "
                        "in the same call (ANTS-1793). \"flip_batch\" "
                        "(ANTS-1690) flips N bullets to one `to_status` "
                        "in a single read + single atomic commit — pass "
                        "`locators[]` (each {id|anchor|headline|"
                        "line_range} + optional per-locator `note` and "
                        "`no_anchor`); an unresolvable locator lands in "
                        "the response `skipped[]` while the rest apply, "
                        "and a locator naming a bullet an earlier one "
                        "claimed is skipped `duplicate_locator`. "
                        "`to_status` resolves op:\"flip\"'s synonyms "
                        "(done/wip/todo/maybe) too. "
                        "Use it to close a whole bundle without N "
                        "round-trips or racing the file watcher. "
                        "\"annotate\" "
                        "(ANTS-1717) appends a `note` to a located "
                        "bullet WITHOUT changing its status — for "
                        "recording partial progress on a still-open "
                        "item; no status flip, no anchor injection. "
                        "\"annotate_batch\" (ANTS-4470) is that op's "
                        "batch form and closes the asymmetry that left "
                        "annotate the only bullet-writing op without "
                        "one: N notes in a single read + single atomic "
                        "commit, where N separate annotates cost N "
                        "reads of a large ROADMAP.md, N commits, and "
                        "raced the file watcher the same way N separate "
                        "flips did before flip_batch existed. Takes "
                        "flip_batch's `locators[]` UNCHANGED — "
                        "{id|anchor|headline|line_range} plus the "
                        "per-locator `note` that array has carried "
                        "since ANTS-1690 — so there is no second shape "
                        "to learn; it is flip_batch with the status "
                        "write omitted, exactly as annotate is flip. "
                        "`to_status` is REFUSED (bad_op_combo), not "
                        "ignored, since a caller who passes one means "
                        "to change status. A locator with no `note` "
                        "writes nothing and is refused into `skipped[]` "
                        "per locator, so one noteless locator does not "
                        "cost the batch its other closures; when every "
                        "locator is noteless the all-failed refusal "
                        "still fires. The envelope lists its items as "
                        "`annotated` / `annotated_count` / "
                        "`would_annotate_count`, since nothing flipped "
                        "(ANTS-7011); each row's `to_status` "
                        "is that item's OWN unchanged status, and the "
                        "batch-wide top-level `to_status` is ABSENT, "
                        "because a single value there could only be "
                        "wrong. A second locator naming an item an "
                        "earlier one claimed is skipped "
                        "`duplicate_locator`, so put two notes for one "
                        "item in one locator's `note` (ANTS-7801). "
                        "Every *_batch op's `skipped[]` row carries "
                        "`input_index`, its position in the input array, "
                        "beside its older bullet_index / locator_index / "
                        "index key. "
                        "\"create_section\" (ANTS-1878) splices a new "
                        "## / ### heading after an existing section — "
                        "pass `after_section` (slug) or `before_section`, "
                        "`level` (2 or 3), "
                        "`title` (or `headline`), optional `intro_body`; "
                        "a missing_field refusal lists every absent one in "
                        "`missing[]`. Returns the "
                        "new slug so a follow-up op:\"append\" / "
                        "op:\"append_batch\" can key on it. "
                        "\"bundle_row\" (ANTS-1691) appends a row to a "
                        "Markdown progress table under a section heading — "
                        "pass `section` (heading text/slug) + `cells` "
                        "(non-empty array of cell strings), optional "
                        "`header` (creates the table if absent), `position` "
                        "(\"end\" default) and `sort_col` (keep the table "
                        "sorted by a column). Pipe-escapes each cell and "
                        "folds newlines to <br>, so a bundle-tracking table "
                        "no longer needs a hand-edit / sed. "
                        "\"set_body\" (ANTS-4808) REPLACES a bullet's WHOLE "
                        "body — locate by id/anchor/headline and pass "
                        "`new_text` alone. `old_text` is REFUSED "
                        "(bad_op_combo) because it scopes nothing, and an "
                        "empty `new_text` clears the body. It is the route "
                        "back for a body whose text cannot be expressed as a "
                        "match, which amend_body has no answer for: three "
                        "sessions reported ending there, one leaving a "
                        "kilobyte of garbled prose in a shipped item. "
                        "Store-backed projects only. It re-derives the "
                        "trailer columns and records the previous body in "
                        "history exactly as amend_body does, and the envelope "
                        "echoes `replaced_body_chars` so the reply says what "
                        "was destroyed. dry_run previewable. "
                        "\"amend_body\" (ANTS-3406) patches a bullet's "
                        "continuation prose in place — locate by "
                        "id/anchor/headline, then replace the EXACT "
                        "`old_text` with `new_text` (unique-match "
                        "guarded; status/headline out of scope; dry_run "
                        "previewable). Use it to fix a stale phrase inside an "
                        "existing bullet's body without a raw text edit. "
                        "ANTS-4550 — a phrase straddling the ~70-col hard "
                        "wrap matches and is amended in ONE call; see "
                        "`old_text`. "
                        "\"backfill_dates\" (ANTS-4501) is the ONE-OFF that "
                        "makes roadmap_query mode:\"report\" answer anything "
                        "about the PAST. The item table's `created` / `shipped` "
                        "columns are stamped going forward from 2026-08-20 and "
                        "are NULL on every row filed before it, so every "
                        "period figure is computed over that empty population "
                        "and the report's `coverage` block says so. This walks "
                        "the project's git history over its roadmap files "
                        "(author dates, oldest first) and fills them: an id's "
                        "`created` is the first commit its bullet appears in, "
                        "its `shipped` the first commit the bullet carries ✅. "
                        "Takes `caller_cwd` (one project per call, like "
                        "roadmap_migrate) and `dry_run`; returns "
                        "`revisions_walked`, `created_written`, "
                        "`shipped_written`, `undated_count` and a capped "
                        "`undated[]` sample of the ids it could not date, "
                        "`shipped_undated_count` (+ `shipped_undated[]`) for "
                        "shipped items the history never showed done, and "
                        "`dialect` (ANTS-5405: a `#### Pass` roadmap is walked "
                        "by the pass that encloses each change). It "
                        "NEVER overwrites a non-NULL date, so it is "
                        "re-runnable and a hand correction survives; it never "
                        "invents one for an id no commit showed; it skips the "
                        "`shipped` COLUMN for any id not currently shipped, so "
                        "a reopened item is not silently re-closed from git; "
                        "and it does not touch `last_modified` at all. "
                        "Refusals: `not_a_git_repo` (no history to walk), "
                        "`project_not_registered` (the store holds no row for "
                        "that root — run roadmap_migrate first), `git_failed` "
                        "(the walk could not complete; nothing was written). "
                        "~4 s over 1525 revisions on Ants Terminal — a one-off, "
                        "not a per-query cost, which is why it is an explicit "
                        "op and never a side effect of a read. "
                        "\"place_by_release\" (ANTS-5315) files each SHIPPED "
                        "item under the release it shipped in: the lowest "
                        "CHANGELOG `## [X.Y.Z]` citing its id, else the lowest "
                        "stable tag holding a commit whose subject begins with "
                        "the id. It reuses or creates one `## X.Y.Z` section "
                        "per release, moves a wave title's leading version to "
                        "its end, and never moves open items or ones a human "
                        "moved. Dry run first is enforced: send dry_run:true, "
                        "read the counts, section changes and sampled moves "
                        "(`sample_limit`), then apply its plan_id. "
                        "\"repair_trailers\" (ANTS-4585 phase 2) is the other "
                        "ONE-OFF: it recovers the `layman` / `source` / `lanes` "
                        "values MIGRATION CUT SHORT, at a hard line wrap "
                        "(ANTS-4542) or at the full stop inside `e.g.` / "
                        "`config.yaml` (ANTS-4596 / ANTS-4597). Those causes are "
                        "fixed; the short values are still stored. The repair is "
                        "a RE-PARSE: the item's legacy inline run was never "
                        "stripped from its body, so the author's full text "
                        "survives in its own prose, and the current parser reads "
                        "it correctly. The bullet is rebuilt from its head line "
                        "and its STORED body only, never from the render — "
                        "`bulletText()` composes a trailer line for every column "
                        "the prose does not declare (ANTS-4599), so re-parsing "
                        "that hands the column straight back and the pass "
                        "becomes a no-op reporting success. **A value is written "
                        "ONLY where the stored one is a strict prefix of the "
                        "re-parse**, so the op can only ever EXTEND a value with "
                        "more of the author's own adjacent prose; `lanes` "
                        "compares element-wise, since a joined string diverges "
                        "on separator spacing alone. Everything else is SKIPPED "
                        "and counted, and that guard is the whole design rather "
                        "than caution: seven measured items hold a column that "
                        "is NEWER than the prose, because a later roadmap_log "
                        "write updated it and left the legacy run alone — an "
                        "unguarded re-parse reverts those to superseded text "
                        "with no second copy to check against. Takes "
                        "`caller_cwd` (one project per call) and `dry_run`, "
                        "which decides every write before opening a transaction "
                        "so the preview reports the real run's counts. Returns "
                        "`items`, `items_with_run`, `repaired`, the per-column "
                        "`layman_repaired` / `source_repaired` / "
                        "`lanes_repaired`, `chars_recovered`, `skipped` and a "
                        "capped `skipped_ids[]`. Idempotent: a second run "
                        "repairs nothing. It CANNOT repair an item whose prose "
                        "no longer carries the run — that text is gone and no "
                        "re-parse recovers it. ANTS-4507 — `strip_runs:true` also "
                        "removes the trailer run a body stored before ANTS-4506 "
                        "still ENDS in, and only where it is redundant: every "
                        "value the run carries equals its column and the prose "
                        "left behind declares none of those keys. Any other "
                        "trailing run is left in place and listed, because the "
                        "file shows the run's value today. Adds `runs_stripped`, "
                        "`strip_skipped` and `strip_skipped_ids[]` (capped at "
                        "500, `strip_skipped_truncated` past it); each removed "
                        "run is recorded in history. ANTS-4543 — it also "
                        "removes a key declared at a line start more than once "
                        "mid-body, deleting each copy equal to its column under "
                        "the same test, counted in `repeats_stripped`. "
                        "Refusals: `project_not_registered` "
                        "(run roadmap_migrate first), `store_failed`. "
                        "ECHO COST (ANTS-5263). A store-served flip or "
                        "annotate echoes only `post_bullets` {id, status, "
                        "headline} by default; `return:\"full\"` echoes the "
                        "whole rendered bullet as `bullet` (`would_be_bullet` "
                        "on a dry run), which grows with every note. "
                        "`fields:[\"ok\",\"id\"]` trims any reply. "
                        "\"convert\" (ANTS-4491) re-imports a "
                        "`github-task-list` or (ANTS-6724) `pass-headings` "
                        "roadmap and republishes it as "
                        "canonical ants-v1, in ONE atomic commit+render — the "
                        "two halves cannot be written separately, because "
                        "every read dispatches on the live file's detected "
                        "dialect and refuses a disagreement with the stored "
                        "`source_format`, so a half-written convert leaves the "
                        "project unreadable. Takes `caller_cwd` alone (plus "
                        "`dry_run` and `backup_to`); it is NOT section-scoped and takes no "
                        "locator. Bullets already carrying an id keep it, and "
                        "an id-less one is ALLOCATED a synthesised "
                        "`<prefix>-S<NNNN>` from its own counter (ANTS-4500), "
                        "so a convert never renumbers what the file already "
                        "declares. The envelope carries `source_dialect`, "
                        "`target_dialect` and an `ids` block — `allocated`, "
                        "`parsed`, `bullets_total`, a capped "
                        "`allocated_ids[]`, and (ANTS-5252) `planned[]` — ONE "
                        "ROW PER BULLET carrying `id`, `origin`, `in_file`, "
                        "the source `line`, and the gated `id_inferred` / "
                        "`layman_missing` flags. On a dry run that table IS "
                        "the deliverable, since the op is a one-way bulk "
                        "rewrite of a version-controlled file that moves a "
                        "counter other documents cite by id: an aggregate "
                        "count cannot be checked against anything, a "
                        "per-bullet list can be read against the file. Scan "
                        "`in_file` (a boolean: true when the file already "
                        "carries the id) — a newly assigned id is visible and "
                        "fixable, a CHANGED one is invisible and permanent. "
                        "`origin` is what the FILE says: `absent` means the "
                        "bullet carries no id there and the load will either "
                        "issue one OR match an existing store item by "
                        "headline, so it deliberately does NOT assert an "
                        "allocation — `allocated_ids[]` names the ids "
                        "actually issued. Every capped list announces its cap "
                        "(`*_truncated` plus `*_shown`). An ALREADY-ants-v1 "
                        "source is accepted, not refused — the op is "
                        "idempotent per bullet, which is what makes it safe to "
                        "re-run over a part-converted file. Refuses "
                        "`project_not_registered` on an unmigrated project (it "
                        "will not migrate implicitly — run roadmap_migrate "
                        "first), `unrecognised_format` on a file carrying no "
                        "dialect signal at all, and (ANTS-6724) "
                        "`id_format_required` on a pass-headings source until "
                        "the project declares `id_format` with a `prefix` and "
                        "a `pattern` its ids match. A real run snapshots the "
                        "store first (`backup_path`) and refuses "
                        "`backup_failed` when it cannot. "
                        "ANTS-5326 — on a github-task-list source it also "
                        "refuses `orphans_present` (with `items_orphaned` and "
                        "`orphaned_ids`) when the store holds items the file "
                        "no longer carries, which the render would otherwise "
                        "publish back; deregister and re-migrate first. "
                        "ANTS-5286 — a real run refuses `text_lost` when the "
                        "rewrite would drop the file's text, unless "
                        "`accept_text_loss:true`. ANTS-5329 — and "
                        "`ambiguous_rematch` when bullets would be paired by "
                        "order, unless `accept_ambiguous_rematch:true`. "
                        "Nothing is written on any of them.");
                    QJsonObject toStatusProp;
                    toStatusProp["type"] = "string";
                    toStatusProp["enum"] = lifecycleEnum;
                    toStatusProp["description"] = QStringLiteral(
                        "Target lifecycle status for op:\"flip\". "
                        "Mapped to 📋/🚧/✅/💭/🚫 emoji by the verb.");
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
                        "Prose appended as indented continuation "
                        "line(s) at the end of the located bullet's "
                        "body — the standard \"Resolved (date): …\" / "
                        "\"Progress (date): …\" close-or-update line. "
                        "Required under op:\"annotate\" (status "
                        "untouched); optional under op:\"flip\" (append "
                        "the resolution note while flipping in one "
                        "call). Scrubbed of leaked tool-call XML like "
                        "op:\"append\"'s body; pre-wrap to ~70 columns. "
                        "ANTS-4549 — a note is PROSE: it may name a trailer key "
                        "(`Kind:`, `Layman:`, `Source:`, `Lanes:`, `Evidence:`) "
                        "only with the label first on its line, which is how the "
                        "render writes a declaration. Mid-line the key would be "
                        "re-parsed as metadata and its following words written to "
                        "that column, so it refuses `body_shadowed`; wrap the key "
                        "in backticks to talk ABOUT it.");

                    // ANTS-3406 — op:"amend_body" operands: replace an
                    // exact single-line substring of the located bullet's
                    // continuation body.
                    QJsonObject oldTextProp;
                    oldTextProp["type"]      = "string";
                    oldTextProp["maxLength"] = 4000;
                    oldTextProp["description"] = QStringLiteral(
                        "op:\"amend_body\" (ANTS-3406) / "
                        "op:\"amend_headline\" (ANTS-4372) — the EXACT substring "
                        "to replace inside the located bullet's continuation "
                        "body. Must occur exactly once (0 → "
                        "body_match_not_found, >1 → body_match_ambiguous, so "
                        "it can't silently clobber unrelated prose). "
                        "Case-sensitive. ANTS-7350 — a miss returns "
                        "`body_tail`, the end of the STORED body verbatim: it "
                        "lacks the composed trailers include_body shows, and "
                        "a backslash in it is a literal one. "
                        "ANTS-4550 — a phrase straddling the "
                        "~70-col hard wrap DOES match and is amended in one "
                        "call: a run of whitespace here matches a run of "
                        "whitespace in the body, so paste the sentence as it "
                        "reads. That pass runs only after an exact match finds "
                        "nothing, and the uniqueness guard above applies to "
                        "it unchanged; a wrapped match re-flows the lines it "
                        "spanned into one and the envelope says "
                        "`wrapped_match:true`; on a store-backed project the "
                        "joined line is re-wrapped to the body's width and "
                        "the reply adds `rewrapped:true` (ANTS-4970). The "
                        "headline is out of "
                        "scope — amend_body edits body prose only. "
                        "ANTS-4612 — the wrapped pass DECLINES a span whose "
                        "continuation lines carry structure a re-flow would "
                        "destroy: column alignment (an internal run of 2+ "
                        "spaces) or the opening of a new list item. Refuses "
                        "`body_match_wrapped_block`, nothing is written, and "
                        "the remedy is to amend ONE line of the block or "
                        "rewrite it so it does not depend on alignment. A "
                        "distinct code because `wrapped_match:true` is also "
                        "true on the benign case, so it cannot be branched on. "
                        "Differing INDENTATION is not the trigger — a bullet's "
                        "hanging indent differs and is an ordinary hard wrap. "
                        "op:\"amend_headline\" is the mirror: it edits the "
                        "HEADLINE text only, with the body out of scope. A "
                        "headline is not immutable metadata (a phase prefix, "
                        "a typo, a renamed subsystem), and without this op a "
                        "four-word change forced a native Read of the whole "
                        "ROADMAP.md — file_outline / read_region do NOT "
                        "satisfy the native Edit tool's read-precondition. It "
                        "works on BOTH backends, by different routes. On a "
                        "MARKDOWN project it patches the bullet line and "
                        "refuses bad_args on a `new_text` that would alter the "
                        "`- <emoji> [ID] **` prefix or the bold delimiters, "
                        "which makes it strictly safer than the hand-edit it "
                        "replaces. ANTS-4668 — on a STORE-BACKED project it "
                        "writes the `headline` COLUMN and re-renders, the same "
                        "path op:\"flip\" and op:\"annotate\" already take. "
                        "There is no prefix guard on that route because the "
                        "column holds the headline TEXT alone (the marker, id "
                        "brackets, emoji and bold delimiters are composed by "
                        "the render); the guard there is bad_args on a "
                        "`new_text` that would leave the headline EMPTY, which "
                        "no locate could find again. It formerly refused "
                        "unsupported_format on a store-backed project, leaving "
                        "a headline immutable for the life of the item while "
                        "body notes accumulated a correction the headline went "
                        "on contradicting. Refusals are "
                        "headline_match_not_found / headline_match_ambiguous; "
                        "the store route echoes the new `headline`. "
                        "ANTS-4097: the success "
                        "envelope echoes `body_paragraph` (the edited line "
                        "with its wrapped neighbours) so you can read the "
                        "joint result without re-reading the file; on a "
                        "store project `body_chars_before` and `body_chars` "
                        "size the whole body (ANTS-7001). It was "
                        "written because a wrapped phrase then took N "
                        "single-line calls, each succeeding, each looking "
                        "right alone, with the paragraph they jointly produced "
                        "checked by nothing — ANTS-4550 removes that split "
                        "rather than mitigating it, and the echo stays. "
                        "op:\"replace_text\" (ANTS-5760) — the literal text "
                        "to replace at EVERY occurrence in every body in "
                        "scope; exact, so a phrase split by a wrap is missed.");
                    QJsonObject newTextProp;
                    newTextProp["type"]      = "string";
                    newTextProp["maxLength"] = 65536;   // ANTS-4841
                    newTextProp["description"] = QStringLiteral(
                        "op:\"amend_body\" (ANTS-3406) — replacement text for "
                        "the unique `old_text` match. Required (the key must "
                        "be present); an empty string deletes the matched "
                        "phrase. Scrubbed of leaked tool-call XML like a "
                        "`note`. ANTS-4576 — and guarded like one: naming a "
                        "trailer key mid-line (`Kind:`, `Source:`, `Lanes:`) "
                        "refuses body_shadowed, because the body this text "
                        "lands in is re-parsed for those keys. Backtick the "
                        "key to mention it; put it first on its own line to "
                        "DECLARE it. DELETING a declaration is safe and no "
                        "longer refuses: `kind` and `source` cannot be empty, "
                        "so the column keeps its value, the render re-emits "
                        "the line canonically below the body, and the envelope "
                        "says `trailer_columns_kept`; `lanes` / `evidence` "
                        "empty to `[]`; `layman`, the only nullable one, "
                        "clears. op:\"replace_text\" (ANTS-5760) takes it "
                        "with the same guard, for every match. "
                        "ANTS-4841 — capped at 4096 characters for "
                        "amend_body and amend_headline, which take a fragment, "
                        "and 65536 for set_body, which takes a whole body.");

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
                            "closure line.");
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
                        "flip to `to_status`. Each is one locator "
                        "(id|anchor|headline|line_range) + optional `note` "
                        "and `no_anchor`. Single read + single atomic "
                        "commit across all of them. ANTS-4470 — also "
                        "required, in the SAME shape, under "
                        "op:\"annotate_batch\", where `note` stops being "
                        "optional: it is the whole operation, and a "
                        "locator without one is refused into `skipped[]`. "
                        "`no_anchor` is inert there (annotate injects no "
                        "anchor), as is any `to_status`, which that op "
                        "refuses at the top level.");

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
                            "pass-headings roadmap (e.g. \"43.5\"), mirroring "
                            "`stable_id`. This is what lets a batch of N "
                            "passes name N designators rather than sharing "
                            "one; the call-level `pass` is the fallback for "
                            "any bullet omitting it. Ignored on GFM / ants-v1 "
                            "roadmaps.");
                        bulletItemProps["pass"] = p;
                    }
                    bulletItem["properties"] = bulletItemProps;
                    QJsonObject bulletsProp;
                    bulletsProp["type"]  = "array";
                    bulletsProp["items"] = bulletItem;
                    bulletsProp["description"] = QStringLiteral(
                        "Required under op:\"append_batch\": the bullets "
                        "to append to `section`. Single read + single "
                        "atomic commit across all of them. Per-bullet "
                        "validation failures land in `skipped[]` while "
                        "accepted bullets still apply (semantic parity "
                        "with flip_batch). ANTS-4580 — `{{id:N}}` in a "
                        "headline, body or layman becomes the id bullet N "
                        "(0-based) receives, so siblings can cite each "
                        "other; one naming a skipped or missing bullet "
                        "refuses the whole call.");

                    // ANTS-1878 — create_section params.
                    QJsonObject afterSectionProp;
                    afterSectionProp["type"] = "string";
                    afterSectionProp["description"] = QStringLiteral(
                        "Under op:\"create_section\", this or "
                        "`before_section` is required: slug of "
                        "an existing ## / ### heading. The new heading "
                        "is inserted at this section's end. ANTS-5315 — "
                        "optional for a level-2 release title such as "
                        "\"0.10.0 — Theme\": omitted, it is placed after "
                        "the greatest lower version (before the first release "
                        "when it is the lowest) and the reply carries "
                        "after_section or before_section with "
                        "placed_by_version:true. Also "
                        "op:\"move_section\"'s destination (ANTS-4958).");
                    QJsonObject beforeSectionProp;
                    beforeSectionProp["type"] = "string";
                    beforeSectionProp["description"] = QStringLiteral(
                        "op:\"move_section\" and op:\"create_section\" — put "
                        "the section before this slug instead of after "
                        "`after_section` (ANTS-4958, ANTS-6995). Not before a "
                        "deeper section: that refuses bad_args.");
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
                        "Allocator strategy under op:\"append\" / "
                        "\"append_batch\". \"counter\" (default) bumps "
                        ".roadmap-counter and renders an [ANTS-NNNN]-style "
                        "id. \"stable_prefix\" requires `stable_id` "
                        "(op:\"append\") or a per-bullet `stable_id` on "
                        "EVERY bullet (op:\"append_batch\", ANTS-2078) and "
                        "writes each bullet with that id verbatim — skip "
                        "the counter for projects that use stable string "
                        "IDs (Sh4, Ts20-FL1, MT8…) (ANTS-1905). When "
                        ".roadmap-counter is missing and stable IDs are "
                        "detected, the counter path's refusal envelope "
                        "(`stable_prefix_unsupported`) points the caller "
                        "at this strategy.");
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
                        "Optional counter-ID prefix for op:\"append\" / "
                        "\"append_batch\" (counter strategy). Overrides "
                        "BOTH the prefix sniffed from existing IDs and "
                        "the project-dir default. Use it on a fresh / "
                        "id-less roadmap to pin the project's prefix "
                        "(e.g. \"DOOM\" → DOOM-0001). When omitted, the "
                        "prefix is sniffed from existing IDs, else "
                        "derived from caller_cwd's leaf directory "
                        "(first 4 id characters, uppercased). Ignored under "
                        "id_strategy:\"stable_prefix\".");

                    // ANTS-2077 — dry_run preview flag; ANTS-2136 and
                    // ANTS-3798 extended it to every op. A new op must
                    // support it too, since the text below says "every op".
                    QJsonObject dryRunProp;
                    dryRunProp["type"] = "boolean";
                    dryRunProp["description"] = QStringLiteral(
                        "Optional. Supported on every op. Returns the "
                        "resolved preview WITHOUT "
                        "writing ROADMAP.md or bumping .roadmap-counter — a "
                        "free pre-flight to verify prefix / format / section / "
                        "locator before committing. Envelope carries "
                        "dry_run:true and reports `bytes` (would-be) in place "
                        "of bytes_written; append/append_batch add the "
                        "would-be id under `would_be_id` / `would_be_ids` "
                        "(ANTS-4508 — NOT `id`/`ids`, which a caller reading "
                        "one field takes for a reservation; nothing is "
                        "reserved and the id is wrong if any other write "
                        "intervenes), formatted bullet(s) and 1-based "
                        "insertion line(s), append_batch reporting "
                        "applied_count:0 + would_apply_count; bundle_row adds "
                        "the rendered `row` plus the row_index / columns / "
                        "created_table the write would have produced. "
                        // ANTS-4463 — the past-tense fields are ABSENT on a
                        // dry run rather than carrying would-be values under
                        // a name that asserts the write happened.
                        "ANTS-4463 — on a store-backed project a dry run emits "
                        "`would_write:[...]` and (where a note was supplied) "
                        "`note_would_append`; the past-tense `files_written` "
                        "and `note_appended` are ABSENT, so a caller that "
                        "branches on either cannot read a preview as a "
                        "completed write. "
                        // ANTS-4548 — measured: the preview RUNS the mutation.
                        "ANTS-4548 — on a store-backed project the preview is "
                        "not a simulation: the store mutation runs inside the "
                        "transaction and is rolled back, so a column CHECK, a "
                        "NOT NULL refusal, the render gate and the divergence "
                        "guard all reach a dry run exactly as they reach the "
                        "real call. What it does NOT cover is the COMMIT and "
                        "the file publish after it — a preview cannot tell you "
                        "the write to disk will land.");

                    // ANTS-2126 — pass designator for op:"append" on a
                    // `#### Pass N.M` heading roadmap.
                    QJsonObject passProp;
                    passProp["type"] = "string";
                    passProp["description"] = QStringLiteral(
                        "Pass designator for op:\"append\" / "
                        "op:\"append_batch\" on a pass-headings "
                        "(`#### Pass N.M`) roadmap (ANTS-2126), e.g. \"43.5\" "
                        "or \"43.5.B\"; validated "
                        "^\\d+\\.\\d+(?:\\.[A-Za-z][A-Za-z0-9]*)?$. REQUIRED "
                        "when the target is a pass-headings roadmap; ignored "
                        "on GFM / ants-v1 roadmaps. Flip/annotate locate a "
                        "pass by its synthesised `PASS-N-M` id (via the `id` "
                        "locator) or `headline`, not via `pass`. "
                        "ANTS-4354 — under op:\"append_batch\" a designator "
                        "may be set PER BULLET (a `pass` on the bullets[] "
                        "item, mirroring `stable_id`), so a batch of N passes "
                        "can name N designators; this call-level value is the "
                        "FALLBACK for any bullet that carries none. Previously "
                        "the batch read neither this nor an item `pass` from "
                        "the schema's point of view, so every bullet refused "
                        "bad_args and the op could write nothing at all on "
                        "this dialect. "
                        "ANTS-4117 — what append RENDERS on this format is "
                        "fixed: `#### Pass <pass> <headline>` + `- "
                        "**Status**: <keyword>` + `body` VERBATIM (not "
                        "indented for you), where <keyword> is the canonical "
                        "todo / in-progress / done / deferred, NOT the "
                        "`status` word you passed; `kind` / `source` / "
                        "`lanes` / `layman` have no slot and are ignored. A "
                        "trailing `---` is emitted only when the file already "
                        "separates its pass blocks that way. Pass "
                        "`dry_run:true` (or read the `bullet` field the write "
                        "envelope echoes) to see the exact block.");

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
                        "`post_bullets` to the success envelope — the "
                        "just-touched bullet(s) in the compact {id, status, "
                        "headline_oneline} shape roadmap_query "
                        "mode:\"headline_only\" emits — so a confirm-after "
                        "read folds into the write (no follow-up "
                        "roadmap_query). \"default\" (omitted) keeps the "
                        "lean envelope (ANTS-2080 append; ANTS-2089 flip). "
                        "On a store-served flip or annotate the default "
                        "already carries `post_bullets`, and \"full\" "
                        "echoes the whole rendered bullet instead "
                        "(ANTS-5263).");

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
                        "column (non-empty). Must match the table's column "
                        "count (or `header`'s length when creating the "
                        "table), else column_mismatch. Each cell is "
                        "pipe-escaped and its newlines folded to <br> so a "
                        "`|` inside a cell can't corrupt the column count.");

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
                                                    "lanes", "evidence"};
                        QJsonObject valueP;
                        valueP["type"] = QJsonArray{"string", "array"};
                        entryProps["id"]    = idP;
                        entryProps["field"] = fieldP;
                        entryProps["value"] = valueP;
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
                        QStringLiteral("evidence"), QStringLiteral("section")};
                    fieldProp["description"] = QStringLiteral(
                        "op:\"amend_field\" — which trailer COLUMN to "
                        "write, or `section` to move the item to the section "
                        "`value` names (ANTS-4948). `headline` is op:\"amend_headline\" and "
                        "`status` is op:\"flip\"; body prose is "
                        "op:\"amend_body\". Only `layman` is nullable: "
                        "kind and source are NOT NULL with no default, so "
                        "an empty value refuses bad_args rather than "
                        "reaching the caller as a raw constraint string.");
                    QJsonObject valueProp;
                    { QJsonArray ty; ty.append(QStringLiteral("string"));
                                     ty.append(QStringLiteral("array"));
                      valueProp["type"] = ty; }
                    valueProp["description"] = QStringLiteral(
                        "op:\"amend_field\" — the replacement value. The "
                        "key must be PRESENT; for `layman` an empty string "
                        "clears the column. `lanes` / `evidence` take an "
                        "array of strings, or the comma-separated form the "
                        "trailer line uses — both are accepted, and the "
                        "stored bytes are canonicalised either way.");
                    QJsonObject beforeIdProp;
                    beforeIdProp["type"] = QStringLiteral("string");
                    beforeIdProp["description"] = QStringLiteral(
                        "op:\"amend_field\" field:\"section\" — file the "
                        "moved items, in locator order, directly before this "
                        "item, which must be filed in the destination. It "
                        "may be the items' own section, which reorders them. "
                        "Omitted, they go after the section's last element. "
                        "Any other field refuses bad_args (ANTS-5380). "
                        "op:\"append\" / \"append_batch\" — file the new items "
                        "landing in `section`, in input order, directly before "
                        "this item, which must be filed there; store-migrated "
                        "projects only (ANTS-6828).");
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
                        "ANY prefix hits \u2014 the standard keeps two live "
                        "spellings for one provenance (`code-quality-review-*` "
                        "was adopted 2026-08-12 and existing `indie-review-*` "
                        "bullets keep theirs), so a scalar-only filter cannot "
                        "ask \"from any review\" in one call. This is the "
                        "axis `kind` cannot carry: measured on this project's "
                        "active items, 36 are review-derived by source and "
                        "only 6 carry `review-fix`/`audit-fix` \u2014 the rest "
                        "are `perf`, `doc`, `refactor`, `marketing`, because a "
                        "review legitimately produces work of any kind. "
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
                        "ANTS-4694 — `elements_written` counts "
                        "the NON-ITEM content carried: prose, older-dialect "
                        "bullets, tables and legends all become `narration` / "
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
                        "no_project, no_roadmap, case_ambiguous, not_utf8, "
                        "too_large (sources over 32 MiB), format_mismatch, bad_args, "
                        "slug_collision, store_failed, migrate_failed, "
                        "mass_deletion, confirm_required, transient_root, "
                        "bad_mode, missing_field, not_found, roadmap_busy, "
                        "roadmap_exists, backup_failed, write_failed. caller_cwd "
                        "Required.");
                    // ANTS-1453 — selection_hint: one sentence on WHEN to
                    // reach for this verb rather than what it does.
                    // ANTS-4480 (reported by AI Prompts and Fin Break, the same
                    // day, having each lost most of a session to it) — this read
                    // "Use ONCE per project", which is the line a session reads
                    // when deciding whether to call the verb at all. Both read it
                    // as one-shot-and-dangerous and did not re-run: one nearly
                    // stopped at "already migrated, nothing to do" (the re-run it
                    // almost skipped reconciled 3 drifted items), the other hand-
                    // edited a 616 KB generated ROADMAP.md instead. Re-ingesting
                    // IS the routine drift repair and the hint now says so.
                    // Two house rules bind this string and both are tested:
                    // ≤ 240 chars (McpSelectionHint HINT-3) and it must open
                    // with "Use " (McpOrientation_Inv7.SelectionHintFormat).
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
                        "Leave a message for whoever next picks up another project, and "
                        "see when it has been read. Addressed to a project by "
                        "export_slug, never to a session. op:\"send\" (needs `to` + "
                        "`body`; to:\"*\" reaches every registered project, a list "
                        "each named one; both return sent[] and refused[]), op:\"inbox\" (default: your unacked mail, newest "
                        "first; include_body adds long bodies), op:\"outbox\" (mail you sent), op:\"ack\" (needs "
                        "`message_id`; idempotent), op:\"projects\" (every "
                        "registered slug, root and github_repo). An entry "
                        "with `acked_at` has been read. Refusals: no_project (run "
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
                        "Claude can find the slug for a repo. `dedupe:true` on "
                        "a send answers with the id of your identical unacked "
                        "message to that project instead of writing a second; "
                        "once that one is acked, the same body sends again. "
                        "Confirmation is two states in "
                        "one nullable column: an entry carrying `acked_at` has "
                        "been read. Every op needs the CALLING project "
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
                        "on ops that already write; UNACKED mail is never "
                        "auto-pruned at any age, because an old unread message "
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
                            "mailbox this is, on every op including the reads.");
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
                        e.append(QStringLiteral("projects"));
                        p["enum"] = e;
                        p["description"] = QStringLiteral(
                            "Default \"inbox\". \"outbox\": mail you sent. \"send\" "
                            "needs `to`, `body`; \"ack\" needs `message_id`. "
                            "\"projects\": every slug.");
                        props["op"] = p;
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
                            "op:\"ack\" — the message to mark read. "
                            "op:\"inbox\" — return just this message, acked "
                            "or not.");
                        props["message_id"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "boolean";
                        p["default"] = false;
                        p["description"] = QStringLiteral(
                            "op:\"inbox\" — also return mail you have already "
                            "acked. Default false, which is the useful view: "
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
                    schema["properties"] = props;
                    setInputSchema(t, schema, {"caller_cwd"});
                    tools.append(t);
                }
}

}  // namespace claudeintegrationdetail
