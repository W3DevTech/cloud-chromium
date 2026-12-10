# Testing accounts

CloudChromium has one shared email/password account for manual testing,
created on 2026-12-10 in the production Neon database:

- Email: `tester@cloudchromium.w3dev.app`
- Password: in `.agents/testing/test-account.local.md` on the maintainer's
  machine. That file is git-ignored because this repository is public and
  anyone can reach the sign-in page.

To recreate the account elsewhere, sign up on the CloudChromium sign-in page
(sign-up is open to anyone) and store the password in a `*.local.md` file here.

Email verification and password reset are not wired yet. zsend.dev is the
planned sender. Until then, a forgotten password means deleting the row in the
`user` table (accounts and sessions cascade) and signing up again.
