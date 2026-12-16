# JSRF-PC development

## Branch and scope

- Jet Set Radio Future (JSRF) is the only supported game. Base implementation, tests, backlog items and release criteria on JSRF and its tools. A gap that affects only other Xbox titles needs no fix, follow-up item or release gate.
- Keep shared code and reference data where they help JSRF. Fix underlying problems in the layer that owns them. This scope does not justify hardcoded exceptions or removing existing functionality.
- Work on `codex/b3`. Check the branch and working tree before editing. Preserve unrelated changes. Leave `main` and `upstream` untouched.
- This workflow supersedes the older main-only, cloud-only editing, device, scheduling and thread procedures in the project docs. Use the technical guidance in [project rules](docs/project-rules.md) and the [build reference](docs/build-and-test-reference.md) where it applies.
- Work through the requested change directly. No device claim, push queue, review pack or separate thread is needed for routine branch work. Use the current request for scope and authorization. Previous approvals expire with their task.
- Keep commits focused. Commit and push only when authorized. For an approved branch push, target `origin/codex/b3` explicitly. Never force-push or disable signing. Merging, tagging and publishing require explicit approval.

## Thread cleanup

- Track the temporary files, worktrees and branches you create. Before finishing, remove your own scratch scripts, intermediate output, redundant logs, temporary builds and disposable copies. Keep the requested deliverables and the evidence needed for follow-up, review, reproduction or release.
- Check ownership, paths, working tree status and outstanding reviews or CI before deleting anything. Preserve uncommitted changes, unique commits and anything another task depends on. Never use blanket cleanup or forced deletion.
- Remove your clean temporary worktrees, then delete your temporary local and remote branches once their work is integrated or confirmed disposable. Verify the remote tip has not changed. Never delete shared or protected branches, including `codex/b3`, `main` and `upstream`.
- If cleanup must wait, record the exact path or branch, why it remains and when to remove it. The thread completing the outstanding work should recheck and finish that cleanup. Verify the resulting status and briefly report what was removed or retained.

## Verification

- Run CI only on GitHub-hosted runners through [GitHub Actions](.github/workflows/ci.yml). The workflow runs on pushes and pull requests. Never use a self-hosted runner or run the CI scripts, containers or test matrix on a personal device.
- No nightly test builds, recurring tests, scheduled playback or automatic device runs. Do not install runners, provision devices or recreate the previous test infrastructure.
- Review the diff locally. Check for whitespace issues, unintended files and private material. Add or update focused tests with code changes. Use hosted CI for execution. If the branch has not been pushed, report CI as pending.
- After an authorized push, check the run for the exact commit. Report failed, skipped or unverified checks accurately. Hosted tests do not establish gameplay, visual quality or performance.
- Make a manual test build or run a device check only when specifically requested. Limit it to the requested revision, platform and purpose. Keep game files, recordings and saves off hosted runners.

## Engineering and release

- Target Linux, including SteamOS, and Windows. Fix the cause in the layer that owns it. Review the mechanism before layering another workaround on a previous fix. Keep structural moves separate from behavior changes.
- Test the production code directly. Avoid timing sleeps, retries that conceal failures, hardcoded exceptions and edits to generated files. Preserve compatibility, attribution and the existing platform abstractions.
- Keep game assets, generated game code, keys, saves, logs, personal information and private project records out of Git. Update relevant technical documentation with the change. Reserve player-facing README edits for releases.
- Summarize the change, checks and remaining risks briefly. Follow the [release checklist](docs/release-checklist.md) for an explicitly requested release. An open critical bug blocks a B3 release.
