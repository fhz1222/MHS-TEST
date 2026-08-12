# Packages

Python test/prototype support code.

Production-oriented C++ code lives under [../cpp](../cpp). Python packages here are for test fixtures, local dry-run scripts, and temporary prototyping only.

## shared

The Python package contains:

- Domain enums and dataclasses.
- VDA5050 order payload primitives.
- Environment config helpers.
- Small stdlib JSON HTTP helpers.
- ID helpers.

The package intentionally has no third-party dependencies and should not become the production service implementation.
