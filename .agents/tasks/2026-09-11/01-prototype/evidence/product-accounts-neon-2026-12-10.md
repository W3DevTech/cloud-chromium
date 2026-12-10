# Product accounts on Neon Postgres (December 10)

- Revision: `ad09ad4` plus the Postgres test timeout change committed with this file.
- Platform: Linux x86-64, Bun 1.4.2, Docker `postgres:17` on loopback, and the
  user's Neon project (connection string redacted; `sslmode=require`).

| Check | Command | Expected | Actual | Exit |
| --- | --- | --- | --- | --- |
| Unit flow on the memory adapter | `bun test ./packages/auth/test` | 12 pass, Postgres case skipped | 12 pass | 0 |
| Same flow on local Postgres 17 | `CLOUD_CHROME_AUTH_TEST_DATABASE_URL=<loopback> bun test ./packages/auth/test` | 13 pass | 13 pass; `account.password` is an scrypt hash, `product_session` holds 43-character digests | 0 |
| Real control-plane process | scratch e2e script: `/product/login/start` → `/auth/authorize` → sign-up → approve → `/product/login/complete` → `/product/spaces` → restart as owner → `/product/logout` | 201 sign-in, session survives restart, owner sees Space, 403 after logout | As expected | 0 |
| Neon migration | `bun run --cwd packages/auth db:migrate` | Five tables created | `account`, `product_session`, `session`, `user`, `verification` | 0 |
| Flow on Neon | `CLOUD_CHROME_AUTH_TEST_DATABASE_URL=<neon> bun test ./packages/auth/test` | 13 pass | First run: Postgres case hit Bun's 5 s default timeout over the network. After a 30 s limit: 13 pass | 1, then 0 |
| Neon cleanup | delete users matching `pg-%@example.test` | No test accounts left | 2 deleted; 0 users, 0 product sessions | 0 |
| Outer suite | `bun test ./packages ./services ./tests/integration` and `bun run typecheck` | No regressions | 244 pass, 27 skip, 0 fail; typecheck clean | 0 |

Not covered: the native macOS browser signing in against a deployed HTTPS
origin, and the boat.dev spike. Both need the VM and DNS.
