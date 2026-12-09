# Development Workflow

This workflow applies to every repository change, by human or agent, regardless of size or file type: code, documentation, comments, CI, configuration, and maintenance edits.

## Before Implementation

1. **Discuss the change in the issue tracker.** Complete [issue-context recovery](../agents/agent-workflow.md#issue-context-recovery), then use a GitHub issue to record the purpose, expected scope, acceptance criteria, and relevant constraints. Do not begin implementation until the scope is agreed with the maintainer.
2. **Fetch current remote state.** From the primary worktree, run `git fetch origin`. For an independent change, inspect and use the current `origin/main` tip. For a dependent leaf, verify the exact recorded parent or base-assembly heads under the stack contract. Never infer the implementation base from an arbitrary local branch.

## Maintainer and agent contributions

The maintainer sets project direction and acceptance criteria, reviews contributions, and decides when to approve and merge them. AI agents can draft issues and comments, implement changes, run checks, and prepare Draft PRs under the repository workflow.

Agents can publish issues, PRs, and comments on behalf of the maintainer when authorized. When an agent materially contributes to a PR, identify the agent and describe its work in the PR body. For example, “Codex implemented the changes and ran the local test suite.” Apply this to new PRs and substantive work added to open PRs.
