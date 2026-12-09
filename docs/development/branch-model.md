# Branch and Pull Request Model

## Independent Changes

An independent change can be built, tested, reviewed, and merged from the latest `main` without another unmerged change. Separate issues or disjoint files alone do not make changes independent.

Independent development uses short-lived feature branches created from the latest `main`. `main` is the only permanent integration branch. A maintainer-approved capability may use a temporary integration branch and dependent leaf stack as described below.

## Independent Pull Request Workflow

1. Fetch the latest remote state and create a feature branch from the current `origin/main`.
2. Implement, validate, and agent-review the change on that feature branch at a recorded head.
3. Unless the user explicitly requests local-only work, normally push the branch and open a Draft pull request directly to `main`; no separate pre-Draft approval is required. Record the exact base, head, and evidence. The maintainer explicitly controls readiness. Ordinary pull request CI reports separate macOS and Windows checks that build the engine and registered test targets, plus the existing `pre-commit.ci - pr` check.
4. After maintainer review and required checks pass, the maintainer adds the pull request to the `main` merge queue. The queue validates the exact queued combination against the latest `main` baseline through the `merge_group` workflow.
5. The maintainer completes the pull request with squash merge, producing one concentrated mainline commit for the reviewed development effort.
6. After the merge is verified on `main`, the maintainer may delete the feature branch.

A queued pull request that conflicts or fails validation can be removed or fixed without indefinitely blocking unrelated candidates. Ordinary pull request runs and merge-group runs use cancellation groups that discard obsolete work for the same candidate while keeping distinct candidates separate.

## Dependent Capability Stacks

Use a stack when a leaf requires unmerged parent code or an earlier leaf's contract. The capability issue records the dependency edges and temporary integration branch. A code dependency supplies the base for implementation. A merge dependency is satisfied when the upstream PR merges into its recorded target. Follow the [development workflow](dev-workflow.md) for each ticket and its dedicated worktree. Confirm scope against the issues and ADRs.

### Recover issue context and record the stack

1. Complete [issue-context recovery](../agents/agent-workflow.md#issue-context-recovery). Report conflicts in the issue, ADR, or review decisions before editing.
2. Create the named capability branch from fetched `origin/main` or verify the approved base and current tip of the existing branch.
3. Record each leaf and dependency in a shared issue, handoff, or task visible to concurrent owners. Include the ticket, owner or unassigned status, worktree, branch, base branch or assembly and its full SHA, parent branch names, dependency PRs and full head SHAs, PR target, current head, review and validation evidence, and state. Update the record whenever a base, head, PR, or state changes.

### Implement and review each leaf

1. Start from the current capability tip or the exact recorded parent PR head. For multiple unmerged parents, assemble their exact heads into a named disposable base in the leaf branch before implementation. Record the assembly head as the implementation and review base along with each parent SHA. Independent leaves and leaves with a usable code base can proceed concurrently.
2. Implement the ticket in its own worktree. Use `/tdd` for testable behavior, validate the result, and commit the change.
3. Run `/code-review` against the recorded implementation base to isolate the ticket's changes. Address findings, rerun validation, and hand off the worktree and evidence for maintainer review at the exact head.

### Publish and integrate stacked PRs

1. After local validation and agent review pass, use `/pr` and follow the [Draft publication procedure](#independent-pull-request-workflow). Use a normal branch push for first publication and record the Draft URL, exact base and head, dependencies, and evidence.
2. In a single-parent stack, target the capability branch from the first leaf and the immediate parent branch from each dependent leaf. Keep each leaf's delivered history linear, with `parent..leaf` containing its ticket commits. Follow a different target when the maintainer has explicitly approved it. A capability-targeted PR with unmerged dependencies includes their changes in its GitHub diff. A multi-parent PR requires review against its recorded assembly because one GitHub base represents only one branch.
3. Integrate each leaf through its own authorized PR merge. An unmerged parent head or a local assembly supplies code for downstream work. Record actual readiness, maintainer approval, and merges separately from local validation.

### Restack After A Parent Changes

1. Before rewriting, confirm affected worktrees are clean. Record the old parent or assembly SHA, old leaf SHA, expected new parent, expected ticket commit set, and current remote leaf tip.
2. Build and run the affected tests on the exact new parent head before rebasing its children. Include test targets that implement or mock any changed interface.
3. Restack children in dependency order. For a single parent, use the old parent SHA as the old base. For multiple parents, rebuild the base assembly from the new exact parent heads and use the old assembly SHA as the old base. In each leaf worktree, replay its ticket commits:

   ```text
   git rebase --onto <new-parent-or-base> <recorded-old-base-sha>
   ```

4. Resolve conflicts within the ticket scope. Check parent ancestry, the exact ticket commit set, linear history, and the ticket-only diff. Rerun validation and `/code-review`, then record the new base, head, and evidence before advancing its descendants.
5. Obtain explicit maintainer authorization before rewriting a published branch. After approval, use the recorded remote SHA as the lease:

   ```text
   git push --force-with-lease=refs/heads/<leaf>:<old-remote-sha> origin HEAD:refs/heads/<leaf>
   ```

   Verify the published head matches the validated local head.

6. When a parent PR merges, retarget its direct child PR to the parent's former base and restack descendants. After a squash merge, use the new integrated commit as the base. Update the shared record and affected PR descriptions with current base, head, validation, and review evidence.

### Keep validation-only assemblies disposable

Use a uniquely named disposable branch for combined validation outside a leaf's recorded implementation base. Record its head and every exact source SHA with the acceptance results. Publish PRs from delivery branches and advance integration state after the corresponding PR merges.

### Validate and deliver the capability

1. Wait until every required leaf PR is `PR-merged`. Verify that the actual capability branch contains every required leaf PR's resulting integration commit; record each integration commit, its containment check, and the exact capability tip. After squash merge, verify the new integrated commit rather than requiring ancestry from the old leaf head. Local leaf merges do not satisfy this gate.
2. Run final `/code-review` and the combined capability acceptance against that exact capability tip. Disposable assembly results are supporting evidence only.
3. After combined acceptance and final agent review pass at the recorded capability head, follow the workflow's default Draft publication procedure for the capability PR to `main` unless explicitly local-only. Maintainer readiness and merge remain separate gates. Claim `main-delivered` only after that PR actually merges and the resulting `main` commit and required checks are verified. Issue closure and cleanup remain separate repository-gated actions.

**Done when:** all required leaf PRs are merged, final capability review and combined acceptance pass on the merged baseline, and the capability either has a `draft-PR-open` PR targeting `main` or is explicitly local-only. Delivery is complete only after merge verification.

### State vocabulary

Use these exact labels in ledgers and handoffs. Apply the PR states to each leaf and to the capability's own PR; do not infer a later state from earlier evidence.

| State | Meaning |
| --- | --- |
| `implemented-locally` | The scoped diff is committed in its dedicated worktree with appropriate local validation; no review, PR, approval, or integration is implied. |
| `agent-reviewed` | Agent review is complete at the recorded head and findings are addressed; subagent review is not maintainer approval. |
| `draft-PR-open` | An agent-reviewed Draft PR exists at the recorded target/base/head with evidence; it is not Ready, approved, merged, or integrated. |
| `PR-open` | The PR is non-draft/Ready after explicit maintainer readiness approval at the recorded head; merge remains separate. |
| `maintainer-approved` | The required maintainer approval is explicit for the current change; the PR is not thereby merged. |
| `PR-merged` | The named PR is actually merged into its recorded target; record the resulting integration commit. |
| `capability-validated` | The capability tip contains every required leaf PR's resulting integration commit, and final capability review and combined acceptance pass at that exact tip; main delivery has not necessarily occurred. |
| `main-delivered` | The capability PR is merged to `main` and the resulting mainline commit and required checks are verified; closure and cleanup remain separate. |

## Scope

This workflow covers contribution CI, branch topology, review, and integration. Versioning, releases, nightly builds, and publishing binary artifacts are outside its scope and remain independent decisions.
