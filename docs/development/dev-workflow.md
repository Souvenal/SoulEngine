# Development Workflow

This workflow applies to every repository change, by human or agent, regardless of size or file type: code, documentation, comments, CI, configuration, and maintenance edits.

## Before Implementation

1. **Discuss the change in the issue tracker.** Use a GitHub issue to record the purpose, expected scope, acceptance criteria, and relevant constraints. Do not begin implementation until the scope is agreed with the maintainer.
2. **Fetch current remote state.** From the primary worktree, run `git fetch origin`. For an independent change, inspect and use the current `origin/main` tip. For a dependent leaf, verify the exact recorded parent or base-assembly heads in the [stack workflow](branch-model.md#dependent-capability-stacks). Never infer the implementation base from an arbitrary local branch.
3. **Use a dedicated worktree.** Make changes in a worktree for the agreed issue and implementation base. Use the primary worktree to fetch and inspect the baseline.

Follow the [branch and PR model](branch-model.md) for validation, publication, review, integration, and cleanup.

## Maintainer decisions and AI disclosure

The maintainer sets project direction and acceptance criteria, reviews contributions, and decides when to approve and merge them.

Identify the agent and briefly describe any substantive AI assistance in the PR body. For example, “Codex implemented the changes and ran the local test suite.” Apply this to new PRs and substantive work added to open PRs.
