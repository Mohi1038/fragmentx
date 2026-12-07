# Safe evaluation and recovery

FragmentX's process replacement is experimental. Use it only with a disposable
or easily restored workload until the exact application, platform, and build
have passed correctness and ownership checks. Do not use it for system-wide
replacement, production services, privileged programs, or applications whose
data cannot be reconstructed. Current benchmark evidence includes workloads
where FragmentX is slower and uses substantially more resident memory than
system `malloc`.

## Run an isolated test

Build and test on the target OS first. Check the local environment:

```sh
build/src/cli/fragmentx doctor
```

`doctor` checks basic facilities such as virtual memory and timers. It does not
test whether a particular target accepts injection or whether FragmentX will
handle all of its allocation calls.

Start with a command that does not modify valuable data, and retain the full
output:

```sh
build/src/cli/fragmentx run --summary -- ./your_program --version
```

For a policy experiment, use a policy generated for the matching trace and
build:

```sh
build/src/cli/fragmentx run --policy ./policy.json --summary -- \
  ./your_program --version
```

The command's exit status is the target's exit status when the runtime starts
and the requested policy routes at least one allocation. Exit status `3` can
mean that FragmentX could not confirm initialization or that no allocation
reached a policy arena. The CLI stops a target when it cannot confirm runtime
initialization. A successful startup handshake only confirms that the shim
loaded; it does not establish complete allocation coverage. Review the runtime
summary's FragmentX-owned and system-fallback counts for every application
under evaluation. A coverage floor is a sanity check, not proof that every
allocator entry point was intercepted.

Do not combine FragmentX with another allocator's preload or interposition
library. Avoid protected/hardened macOS targets, Linux secure-execution
programs, statically linked programs, and applications that call allocator
specific APIs not covered by the target platform's shim. See
[`platform-support.md`](platform-support.md) for the current interface list
and limitations. `fragmentx run` sets the platform injection variable for its
child; it does not make unsupported applications compatible.

## Disable FragmentX and recover

The safest rollback is to run the application directly, without `fragmentx run`
and without manually setting allocator injection variables:

```sh
./your_program
```

If you manually configured injection in a shell, remove only the FragmentX
entry from that shell before launching the application. For an isolated shell
where the variable contains only FragmentX, these commands clear it:

```sh
unset LD_PRELOAD                 # Linux
unset DYLD_INSERT_LIBRARIES      # macOS
unset FRAGMENTX_POLICY FRAGMENTX_SUMMARY FRAGMENTX_TRACE_OUTPUT
```

Do not clear a shared shell's preload variable if it contains other required
libraries; open a clean shell or restore the value recorded before the test.
The `fragmentx run` command does not modify the parent shell's environment.

If the target crashes, exits unexpectedly, or produces different output:

1. Stop using the FragmentX result and rerun the same command directly.
2. Compare exit status, application output, and any generated files with the
   direct run. Restore inputs from a backup if the test was not read-only.
3. Save the exact command, FragmentX version, OS, architecture, build type,
   policy file, stdout/stderr, exit status, and runtime summary. Do not retry
   against valuable data until the difference is understood.
4. Reproduce with a small disposable input and report a bug with those details.

Trace and policy files may contain process addresses, allocation-site hashes,
workload shape, and paths. Treat them as potentially sensitive when sharing;
make a redacted copy for external reports and retain the original privately.

## Memory and process lifetime

The replacement runtime and allocator metadata are intentionally retained for
the process lifetime. The allocator may retain mapped regions after objects
are freed. Current region-capacity and bump-cursor counters are allocator
accounting, not resident-set measurements. Measure process RSS separately for
the actual workload, and do not infer lower RSS from lower reported internal
slack. The 16 MiB experimental region setting reduced RSS for one Git workload
but reduced allocator ownership coverage and did not help SQLite; it is not the
default configuration.

## Reporting a reproducible issue

Include the smallest reproducing command and input, target platform and
architecture, compiler/build configuration, FragmentX version or source
revision, whether the run used a policy, output comparison, runtime ownership
and fallback counts, and exact exit status. Attach trace or policy data only
after considering the privacy note above. Never describe a trace replay as
execution of the original application or as evidence of application-level
performance.
