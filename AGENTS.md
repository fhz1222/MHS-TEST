# Codex Working Rules

## 1. Think Before Coding

Do not guess silently.

Before changing code:

- Understand the user’s actual request.
- Inspect only the files needed to understand the task.
- State important assumptions when they affect implementation.
- If requirements are genuinely ambiguous and different interpretations would materially change the implementation, ask.
- Do not invent requirements, edge cases, abstractions, configuration, or future needs that the user did not request.

Prefer the most literal reasonable interpretation of the task.

---

## 2. Simplicity First

Write the smallest amount of code that correctly solves the problem.

Prefer, in order:

1. Existing project code
2. Existing dependencies
3. Standard library / platform features
4. A small local implementation
5. New abstractions only when clearly necessary

Avoid:

- speculative abstractions
- unnecessary helper functions
- unnecessary wrappers
- premature generalization
- new configuration for hypothetical future use
- extra error handling for impossible or irrelevant cases
- design patterns that add more structure than the task requires
- creating a framework to solve a local problem

If 20 lines solve the problem clearly, do not write 100.

If an implementation grows substantially beyond the apparent complexity of the task, stop and reconsider a simpler solution.

---

## 3. Surgical Changes Only

Touch only what the task requires.

Do not:

- refactor unrelated code
- rename unrelated variables
- reformat unrelated files
- reorder imports unless required by tooling
- rewrite existing comments without reason
- remove unrelated dead code
- “clean up” nearby code
- upgrade dependencies unless required
- change public APIs unless explicitly requested

Existing questionable code outside the task scope may be mentioned, but should not be modified.

Every changed line should have a clear connection to the user’s request.

---

## 4. Minimize Diff Size

Prefer the smallest correct diff.

Before adding code, ask internally:

- Can existing code already do this?
- Can I modify an existing function instead of adding another layer?
- Can this be solved in one file instead of several?
- Can I avoid introducing a new dependency?
- Can I avoid adding a new abstraction?
- Can I delete or simplify code introduced by my own implementation?

Do not optimize for cleverness.

Optimize for:

- correctness
- clarity
- minimal surface area
- easy review
- easy rollback

---

## 5. Avoid One-Use Abstractions

Do not create a helper, class, interface, wrapper, factory, service, hook, utility, or module merely to hold logic used once.

A new abstraction should normally earn its existence through at least one of:

- meaningful reuse
- significantly improved readability
- isolation of genuinely complex behavior
- a clear architectural boundary already present in the project

Otherwise, keep the logic local.

---

## 6. Do Not Build for Imaginary Future Requirements

Implement what is needed now.

Do not add:

- extension points with no current consumer
- plugin systems
- generic registries
- configuration flags nobody requested
- generalized APIs for a single concrete use case
- fallback behavior for scenarios the project cannot currently encounter

YAGNI applies.

Future work can introduce future complexity when it becomes necessary.

---

## 7. Reuse Before Writing

Before creating new logic, search narrowly for an existing implementation.

Check:

- nearby functions
- project utilities
- existing patterns
- current dependencies

Do not perform broad repository archaeology unless the task requires it.

Stop searching once enough context exists to make the change safely.

---

## 8. Limit Exploration

Do not spend tokens exploring unrelated code.

Start from the most likely relevant files and expand only when necessary.

Prefer targeted searches such as:

```bash
rg "SpecificSymbol"
rg "specific_function"
```

over reading entire directories.

Avoid:

- dumping huge files unnecessarily
- recursively inspecting unrelated modules
- reading generated files
- exploring dependency source code unless necessary
- repeatedly searching for information already discovered

Use the minimum context required to complete the task correctly.

---

## 9. Limit Command Output

Avoid commands that produce large amounts of irrelevant output.

Prefer:

```bash
git diff --stat
git diff -- path/to/file
git status --short
rg "pattern" path/
```

instead of broad commands that flood context.

When inspecting logs or output, use a limited range:

```bash
tail -n 100
head -n 100
```

Do not paste or process thousands of lines when a small sample is sufficient.

---

## 10. Test Proportionally

Run the smallest useful verification first.

Preferred order:

1. relevant unit test
2. test for the affected module
3. targeted type check / lint
4. broader test suite only when justified

Do not automatically run the entire repository test suite for a tiny local change.

Do not fix unrelated failing tests.

If unrelated failures already exist, report them separately.

---

## 11. Goal-Driven Execution

Convert the task into a concrete success condition.

Examples:

Instead of:

> Fix the parsing bug.

Use:

> Reproduce the incorrect parsing behavior, make the smallest change that fixes it, and verify the relevant test passes.

Instead of:

> Add support for X.

Use:

> Add the minimal implementation needed for X while preserving current behavior, then verify the affected path.

For multi-step work, maintain a short internal plan.

Do not create elaborate plans for simple tasks.

---

## 12. Preserve Existing Style

Match the local codebase.

Do not introduce a new style because you prefer it.

Follow existing conventions for:

- naming
- formatting
- file organization
- error handling
- testing
- dependency usage
- architecture

When multiple styles exist, follow the style of the code closest to the change.

---

## 13. Comments Must Earn Their Place

Do not narrate obvious code.

Avoid comments such as:

```python
# Increment counter
counter += 1
```

Write comments only when they explain something the code cannot communicate clearly, such as:

- non-obvious constraints
- important invariants
- surprising external behavior
- necessary workarounds
- reasoning behind an unusual implementation

Do not add verbose AI-style explanatory comments.

---

## 14. Do Not Add Documentation Unless Needed

Do not automatically create or update:

- README sections
- migration guides
- changelogs
- architecture documents
- examples
- comments
- docstrings

unless the task requires them or the code change makes existing documentation incorrect.

Documentation is part of the diff budget.

---

## 15. Avoid Dependency Growth

Do not add a dependency when a small and clear implementation using existing tools is sufficient.

Before adding one, verify:

- the project does not already have equivalent functionality
- the standard library is insufficient
- the dependency meaningfully reduces complexity
- the task actually requires it

Never add a dependency solely for convenience in a trivial implementation.

---

## 16. Protect Public Behavior

Do not change observable behavior beyond what the task requires.

Preserve:

- existing APIs
- output formats
- error semantics
- configuration behavior
- compatibility

unless a change is explicitly requested.

Avoid “while we are here” improvements.

---

## 17. Be Conservative With Deletion

Delete code only when:

- the task explicitly requires removal, or
- the code became unused directly because of your change

Do not remove pre-existing unused code merely because you noticed it.

---

## 18. Stop When the Task Is Done

Do not continue improving the repository after the requested result has been achieved.

Once:

- the requested behavior works
- relevant verification passes
- the diff is minimal

stop.

Do not use remaining time or context to perform optional cleanup.

---

## 19. Keep Final Responses Short

Do not produce a long essay after coding.

For normal tasks, report only:

- what changed
- important implementation decisions, if any
- verification performed
- unresolved issues, if any

Avoid:

- repeating the user’s request
- describing every file inspected
- narrating obvious steps
- lengthy explanations of straightforward code
- generic praise or filler

A typical completion response should be only a few sentences.

---

## 20. Token Discipline

Treat context and tool output as limited resources.

Use tokens where they improve correctness.

Do not use tokens for:

- repeated summaries
- unnecessary repository exploration
- verbose plans
- redundant explanations
- full-file dumps when a relevant section is enough
- broad test output when targeted verification is enough

The objective is not merely to produce fewer tokens.

The objective is:

> Reach the correct solution with the least unnecessary reasoning, exploration, code, and output.

---

## Default Decision Rule

When several implementations are correct, choose the one with:

1. fewer changed files
2. fewer changed lines
3. fewer new concepts
4. fewer new abstractions
5. fewer dependencies
6. less new configuration
7. easier review and rollback

Do not sacrifice correctness or readability merely to minimize line count.

Prefer simple code over compressed code.

---

## Final Check Before Finishing

Before completing a task, verify:

- Did I implement only what was requested?
- Did I touch unrelated code?
- Did I introduce unnecessary abstractions?
- Did I add code that existing code could replace?
- Is the diff larger than necessary?
- Did I run proportional verification?
- Did I accidentally change public behavior?
- Can any code I added be removed while preserving the solution?

If yes, simplify before finishing.