# ANTS-5175 — Test history

INV-1. Content, staging and untracked paths affect the fingerprint. Touches do not. Reject late edits and excessive input.
INV-2. Each runner contributes only named passes, up to 20,000. They stay out of tests.json and replies.
INV-3. Only different runs of the same runner on identical known code can flag a failure. Other replies stay unchanged.
INV-4. Invalid history starts empty. Keep the newest 200 runs within 4 MiB and list the newest 50 flips.
INV-5. Both verbs feed history. Only test_results record replaces the last result.
INV-6. Recorded runs without a finish time never count towards a verdict. Untracked audit cache files never change a key.
INV-7. Ctest requires a build folder inside the project and an unchanged Ninja log of at most 64 MiB. Focused runs check the log before and after.
