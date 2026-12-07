# Pull request

## What and why
Describe the problem and the change. Link the issue it closes (e.g. `Closes #123`).

## Type
- [ ] Bug fix
- [ ] Feature
- [ ] Refactor (no behavior change)
- [ ] Docs / tests only

## Safety
- [ ] This change does not weaken any fail-closed refusal (admission, stopped writes, exact
      undo, retained caves, ownership checks).
- [ ] If it touches patching/hooking, tests cover the refusal path as well as the success path.

## Testing
- [ ] `hexforge_data_test` passes
- [ ] `umf_test` passes
- [ ] Admission / controller / ui-stack / native-debugger / probes pass
- [ ] New or updated tests included for this change

## Notes for reviewers
Anything tricky, and any known limitations or follow-ups.
