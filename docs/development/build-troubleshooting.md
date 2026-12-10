# Build Troubleshooting

Common build failure signatures and recovery steps for SoulEngine.

## Generic configuration failure: `error: <no error object>`

**Signature.** Configuration or package resolution fails with `error: <no error object>` or reports that a declared package is missing from every repository. A later build may also fail to link a package that previously resolved.

**Cause.** xmake lost its package-cache/configuration state: after `xmake clean --all`, a wiped `.xmake/` directory, or a package-repo sync, the local package index no longer resolves project-defined or repo packages.

**Repair.**

```bash
xmake repo -u   # resync package repos (required when .xmake was deleted)
xmake f -y      # reconfigure
xmake -y        # build
```

Restore package resolution before investigating any remaining linker errors.

## Stale module dependency scans

**Signature.** A source file cannot import an existing module after its dependencies change. Clang may report `definition of module 'X' is not available` or `fatal error: module 'X' not found`.

**Possible cause.** If the module is present and its dependency is declared correctly, xmake's cached dependency scan may predate the import change.

**Repair (escalating, stop at the first one that works).**

1. Rebuild the affected targets narrowly: `xmake -y <TargetA> <TargetB>`.
2. Regenerate the scan of the owning module: `xmake -y -r <Module>`.
3. Reconfigure with `xmake f -c -y -m <current-mode>`, substituting the worktree’s existing build mode, then rebuild the affected targets.

## Clang frontend crashes

**Signature.** A compile command reports `clang frontend command failed due to signal`.

**Recovery.** If the crash repeats after reconfiguration, identify the failing target from the build log. When a module has separate interface and implementation targets, clean both if they are affected. Replace the placeholders below with the actual target names.

```sh
xmake clean <affected-targets>
xmake -y <affected-targets>
xmake test --output-on-failure '<test-target>/*'
```

Run the last command when a registered test covers the affected code. If the crash persists, save the compiler version and failing invocation for diagnosis. A successful rebuild establishes recovery, while the cause of the crash still requires investigation.

## `xmake clean --all` is not a troubleshooting tool

`xmake clean --all` can invalidate local package configuration. Start with the target-scoped rebuild and reconfiguration above. If a full rebuild is needed, remove the project-generated `build/` directory after verifying its resolved path is inside the workspace, run `xmake repo -u`, then reconfigure in the existing build mode.

## Missing system packages

`vulkan-headers`, `volk`, `slang`, `tracy`, and `imgui-club` must be present for full-tree configuration. When one is missing, configuration fails before any compilation — the error is a package-resolution error, not a source error. Check the failure message for the package name before suspecting code.
