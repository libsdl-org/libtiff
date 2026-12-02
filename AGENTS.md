# Guidance for AI agents and assistants

This file provides guidance for AI coding agents and assistants working on
the libtiff source tree.

## AI policy

The libtiff project permits the responsible use of AI tools. Read and follow
the [AI policy](doc/sphinx/project/ai-policy.rst). In particular:

- A human submitter is fully responsible for every merge request, commit,
  issue, security report and comment. Do not open merge requests or issues,
  or post comments, on the project's behalf without a human who has reviewed
  the content and takes responsibility for it.
- The human submitter must read, understand, review and test all
  AI-generated code and documentation before it is submitted. Keep changes
  focused and explain them clearly so that this review is practical.
- AI tools are not authors. Do not add `Co-authored-by:` or similar
  authorship trailers for AI tools to commit messages. The human submitter
  is the commit author.
- Disclose AI assistance, naming the tool and model (with version, where
  known):
  - in commit messages, with an `Assisted-by: <tool> (<model>)` trailer;
  - in merge request descriptions, stating the tool, model and what it was
    used for;
  - at the end of issue and security report text.
- Do not reproduce existing code or text from other projects, or produce
  code closely derived from it, unless it is known to be compatible with the
  libtiff license. Write original code, and tell the human submitter if
  any output may be derived from an identifiable existing source.
- Do not file or draft bug or security reports that have not been verified
  with a minimal reproducer against the current development sources.

## Project overview

- `libtiff/` - the TIFF library (C).
- `tools/` - supported command-line tools; `archive/` - unsupported tools.
- `test/` - test programs and scripts, with test images in `test/images/`.
- `doc/sphinx/` - Sphinx (reStructuredText) documentation and manual pages.
- `doc/doxygen/` - Doxygen library reference pages and configuration.
- `build/` - CI scripts (not a build directory).

Both CMake and Autotools builds are supported, and changes to the build or
test suite must be made to both (for example, a new test program must be
added to `test/CMakeLists.txt` and `test/Makefile.am`, and a new
Sphinx documentation file to `doc/sphinx/Makefile.am`).

## Building and testing

CMake (as used by CI; see `build/gitlab-ci`):

    cmake -S . -B cmake-build -DCMAKE_BUILD_TYPE=Debug \
        -Dfatal-warnings=ON -Dextra-warnings=ON
    cmake --build cmake-build
    ctest --test-dir cmake-build --output-on-failure

Autotools:

    ./autogen.sh
    ./configure
    make
    make check

Unit tests (optional; require GoogleTest):

    cmake -S . -B cmake-build -Dunit-tests=ON &&
        cmake --build cmake-build && ctest --test-dir cmake-build -L unit
    ./configure --enable-unit-tests && make check

All changes must build without warnings and pass the test suite. Bug fixes
should include a regression test where practical. Changes in a merge
request must be covered by unit tests of the core functionality and all
edge cases of each added or changed function, where practical. Put new
tests in `test/unit/`, following `doc/sphinx/project/unit-tests.rst`.

Library code is documented with Doxygen; see `doc/doxygen/guide.md`. New or
changed declarations need complete markup, which CI enforces with:

    cmake -S . -B build-doxygen -Ddoxygen=ON -Ddoxygen-checks=ON
    cmake --build build-doxygen --target tiff-doc-doxygen-check

## Code style

- C code is formatted with `clang-format` using the repository's
  `.clang-format`; the `pre-commit` configuration in
  `.pre-commit-config.yaml` applies it. Do not reformat unrelated code.
- Generated files such as `libtiff/tif_fax3sm.c` and `libtiff/tiffvers.h`
  must not be reformatted.
- The library must remain portable C; avoid compiler- or platform-specific
  constructs unless guarded, and preserve the public API and ABI.
- libtiff parses untrusted input. Check sizes and offsets read from files,
  guard against integer overflow, and report errors through `TIFFErrorExtR()`
  rather than `assert()`.

## Commits and merge requests

- Commit messages use a `component: summary` subject line, for example
  `tif_read: fix signed overflow in TIFFReadRawTile1 bounds check`.
- Make each commit a logically complete change, and keep merge requests
  focused on a single topic.
- Merge requests are made against `master` on
  [GitLab](https://gitlab.com/libtiff/libtiff).
- Every merge request must have a corresponding GitLab issue. Find or
  draft the issue before the merge request; the human submitter files it.
- Name the branch `<issue>-<short-description>`, starting with the issue
  number, for example `1006-ojpeg-unset-compression`, including branches
  in forks. GitLab then links the merge request to the issue and adds
  `Closes #1006`; the branch name does not copy the issue's labels.
- Reference the issue in the merge request description (`Closes #1006`,
  or `Related to #1006`).
- Setting labels needs the Planner role or higher on issues and the
  Developer role or higher on merge requests; being the author is not
  enough, so fork contributors cannot set labels. If the human submitter
  has the Developer role, copy the issue's labels to the merge request
  with `glab mr create --related-issue <issue> --copy-issue-labels`, or
  pass them explicitly with the REST API. Otherwise, suggest labels in
  the description for a maintainer to apply.

## Labels

Issues and merge requests are labelled by what they affect and what goes
wrong. The full list, with the purpose of each label, is in
[doc/sphinx/project/labels.rst](doc/sphinx/project/labels.rst). When
drafting an issue or merge request, suggest labels at the end of the
description (or set them, if the human submitter has permission and asks
you to):

- At least one area label, naming where the fix goes:
  - `codec:` ccitt, deflate, jbig, jpeg (8- and 12-bit), lerc, logluv,
    lzma, lzw, next, none, ojpeg, packbits, pixarlog, predictor, thunder,
    webp, zstd, new (requests for new schemes).
  - `lib:` open-close, io, dir-read, dir-write, fields (tags,
    `TIFFSetField`/`TIFFGetField`), custom-dir (EXIF/GPS), read, write,
    strile (strip/tile geometry and sizes), rgba (`tif_getimage.c`), color,
    codec-api, print, swab, memory (allocation, error handlers), cxx, api
    (public headers, symbols, ABI).
  - `format:` bigtiff, ycbcr, dng.
  - `tool:` one per tool in `tools/` (for example `tool:tiffcp`), plus
    `tool:common` (shared tool code, `port/`) and `tool:archived`.
  - `contrib:` addtiffo, iptcutil, oss-fuzz, other.
  - `build:` cmake, autotools, dependencies, packaging, warnings; and `ci`.
  - `platform:` windows, macos, 32-bit, big-endian, other (only for
    platform-specific problems).
  - `doc:` api, tools, project; `test:` regression, unit, images.
- Exactly one `type::` label: bug, feature, enhancement, refactor,
  question, proposal.
- For bugs, one or more `effect:` labels: out-of-bounds, use-after-free,
  null-deref, integer-overflow, uninitialised, leak, resource-exhaustion,
  assertion, wrong-output, error-handling, compatibility, performance,
  build-failure.
- For bugs, exactly one `trigger::` label for the most exposed path:
  `crafted-file` (reading a malformed file), `writer` (writing
  caller-supplied data), `api-misuse` (an unusual or invalid API call
  sequence), `cli` (tool command-line arguments). Do not describe an
  api-misuse bug as reachable from a crafted file.
- `security` only for real security impact, `cve` once a CVE exists, and
  `regression` if it worked in an earlier release.
- `source::ai-tool` for problems found with an AI tool;
  `source::fuzzer`, `source::coverity` or `source::static-analysis` for
  those tools.
- `status::`, `resolution::` and `good-first-issue` labels are for
  maintainers; do not suggest them.

Labels written `family::value` are GitLab scoped labels: only one value
per family can be set at a time.
