# Phase 0 logs

- `main_pinned_beast_build.log`: `main@5a5a9c5` exactly as pinned (Beast `boost-1.74.0` via
  FetchContent) against system Boost 1.90. It fails with
  `boost/asio/handler_alloc_hook.hpp: No such file or directory`.
- `clean_clone_build.log`: a fresh `git clone` with no FetchContent overrides, so every
  dependency was downloaded from GitHub. Configure, build, and all 6 tests pass.

The clean clone was taken from a temporary commit `cd12bde`, which was un-committed afterwards
at the owner's request (no commits on this branch). Its tree, `b701b3540ca8`, is
byte-identical to the Phase 0 change, checked with `git rev-parse cd12bde^{tree}` against
`git write-tree`. The final state is re-verified the same way at the end; see
`bench/results/final/`.
