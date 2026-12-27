# A value Claude asks for, typed where Claude cannot see it

ANTS-7223. The contract is
[`docs/specs/ANTS-7223-secret-box.md`](../../../docs/specs/ANTS-7223-secret-box.md);
its § 3 names what each file here checks.

- `test_env_secret.cpp` — the `.env` file and git, against real git and a real shell.
- `test_secret_box.cpp` — the window, and the built `ants-secret-box`.
- `test_secret_requests.cpp` — the verb, with a shell script as the program.
