Unit Tests and Coverage
=======================

.. image:: ../images/cover.jpg
    :width: 110
    :alt: cover


Overview
--------

In addition to the existing regression tests in ``test/``, LibTIFF has a
unit test suite, written in C++ with `GoogleTest
<https://github.com/google/googletest>`_, in ``test/unit/``.  The unit tests
exercise library internals directly, including functions which are not
part of the public API, and are intended to complement rather than replace
the tool-based regression tests.

The unit tests are optional.  They require a system installation of
GoogleTest; they are skipped automatically when it is not available.


Enabling and running the tests
------------------------------

CMake
~~~~~

The ``unit-tests`` option accepts ``ON``, ``OFF`` or ``AUTO`` (the default).
With ``AUTO`` the tests are built if GoogleTest is found by
``find_package``, and silently skipped otherwise.  With ``ON``, a missing
GoogleTest is an error.  The unit tests also require the regression test
option ``tiff-tests`` to be ``ON`` (its default).

::

    cmake -S . -B cmake-build -Dunit-tests=ON
    cmake --build cmake-build
    ctest --test-dir cmake-build -L unit --output-on-failure

The ``-L unit`` label selects only the unit tests; without it, ``ctest``
runs the complete suite.

Autotools
~~~~~~~~~

Use ``--enable-unit-tests``.  In the default (auto) mode the tests are
skipped unless their requirements are found, including static libraries.  The requirements are:

- C++ support (``--enable-cxx``),
- static libraries enabled (the tests link against the static archive),
- GoogleTest, located with ``pkg-config``.

::

    ./configure --enable-unit-tests
    make
    make check

To run only the unit tests, run ``make check`` in the ``test/unit``
directory.

.. note::

    *Maintainers:* ``configure.ac`` uses ``PKG_PROG_PKG_CONFIG`` and
    ``PKG_CHECK_MODULES``, so running ``autogen.sh`` requires ``pkg.m4``
    (installed with the ``pkg-config`` development files) to be present.


Writing tests
-------------

Tests live in ``test/unit/``, and must be added to both
``test/unit/CMakeLists.txt`` (``tiff_unit_test(<name>)``) and
``test/unit/Makefile.am`` (``check_PROGRAMS`` plus ``unit_<name>_LDADD``).  There are
two patterns, named after the module under test (``tif_dirread.c`` in
the examples below).

Tests of internal interfaces
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

``test_<module>.cpp``, for example ``test_dirread.cpp``, includes the
internal headers (``tiffiop.h`` and friends) and calls internal
(non-static, ``_TIFF``-prefixed or otherwise unexported) functions.  It is
linked against the static library archive: the ``tiff_unit`` target in
CMake, and ``libtiff.la -static`` in Automake.  Use this pattern
whenever the function you wish to test is reachable through a header.

Tests of static functions
~~~~~~~~~~~~~~~~~~~~~~~~~

``test_<module>_internals.cpp``, for example ``test_dirread_internals.cpp``,
directly includes the library source file (``#include "tif_dirread.c"``)
so that the test can call ``static`` functions and see file-local types.
Use this pattern for narrowly scoped helpers, such as range checks, which
are not worth exposing.  It has several caveats:

- The test translation unit contains its own copy of the module.  It
  must precede the library archive on the link line so that its copies of
  the symbols are used and the archive member is not pulled in as well
  (which would give duplicate symbols).  The build files already do this;
  follow the existing entries when adding a test.
- Unity builds must be disabled for the test targets (CMake
  ``UNITY_BUILD OFF``, which ``tiff_unit_test()`` sets), since combining
  them with other sources would merge the module into unrelated
  translation units.
- Because the included module is compiled as part of the test, the
  library's own coverage of that module comes from the test's copy.

Test fixtures
~~~~~~~~~~~~~

``test/unit/tiff_test_support.h`` provides the shared fixtures, in the
``tifftest`` namespace:

``MemoryTiff``
    Creates and opens a TIFF file held entirely in memory, so that tests
    need no files on disk and can construct malformed files easily.

``ErrorCapture``
    Installs error and warning handlers for the duration of a test and
    records the messages, so that tests can assert on diagnostics.

Promoting static functions
~~~~~~~~~~~~~~~~~~~~~~~~~~

A function tested via direct inclusion may later be *promoted* to an
internal (non-public) interface so that the ordinary test pattern can be
used.  Promote a static function when:

- it has meaningful logic of its own;
- it is a shared seam, that is, used or useful to other modules; or
- its direct-include test is becoming unwieldy.

To promote a function:

- rename it with a ``_TIFF`` prefix;
- declare it in ``tiffiop.h`` (or in a per-module internal header) with
  complete Doxygen markup;
- do **not** add it to the version script or the Windows ``.def`` files,
  since it is not part of the library's exported interface.

``_TIFFReadDirEntryCheckedRational`` in ``tif_dirread.c`` is an example.


Coverage analysis
-----------------

Code coverage is measured with ``gcov`` instrumentation and reported with
`gcovr <https://gcovr.com/>`_, which must be installed.  Coverage is
most meaningful with a Debug build.

CMake
~~~~~

::

    cmake -S . -B cmake-build -DCMAKE_BUILD_TYPE=Debug \
        -Dunit-tests=ON -Dcoverage=ON
    cmake --build cmake-build
    ctest --test-dir cmake-build -L unit
    cmake --build cmake-build --target coverage

``-Dcoverage=ON`` adds the ``--coverage`` compiler and linker flags, and
provides a ``coverage`` target which runs ``gcovr``.  The HTML report
(``index.html``), a Cobertura XML report (``cobertura.xml``) and a text
summary are written to the ``coverage/`` directory in the build directory.

Autotools
~~~~~~~~~

Configure with ``--enable-coverage``, which adds the instrumentation flags,
then build and run the tests::

    ./configure --enable-unit-tests --enable-coverage
    make
    make check

``gcovr`` is then run manually from the build directory.  The following is
the canonical invocation, where ``/path/to/source`` is the absolute path
of the source tree::

    gcovr --root /path/to/source \
        --filter '/path/to/source/libtiff/' \
        --merge-mode-functions merge-use-line-min \
        . \
        --html-details coverage/index.html \
        --cobertura coverage/cobertura.xml \
        --txt

The ``--filter`` argument must be an absolute path.  The ``.`` is the
directory searched for coverage data; it must precede ``--txt``, which
would otherwise take it as its output file.  Create the ``coverage``
directory first.  With Apple Clang, also pass
``--gcov-executable "xcrun llvm-cov gcov"``; with other Clang builds, pass
``--gcov-executable "llvm-cov gcov"``.

Continuous integration
~~~~~~~~~~~~~~~~~~~~~~

The ``coverage`` job in the GitLab CI pipeline (which runs only in the main
repository) builds with coverage enabled, runs the unit tests, and
publishes the Cobertura report.  GitLab uses this to annotate the lines
of merge request diffs as covered or uncovered, so a merge request's new
code can be checked for test coverage directly in the diff view.


Testing policy for contributions
--------------------------------

Unit tests are part of how changes to the library are reviewed, and the
following is expected of merge requests, from human and AI-assisted
contributors alike.  It applies to the code a merge request adds or
changes, and does not require existing, untouched code to be retrofitted
with tests.

- A merge request which adds or changes library functions must, where
  practical, create or update unit tests covering those functions.
- The tests should exercise both the core functionality and the edge
  cases of each function: boundary values, error paths and the
  diagnostics they report (using ``ErrorCapture``), overflow conditions,
  and both byte orders where byte order is relevant.
- Choose the mechanism following `Writing tests`_: test through the
  internal headers where the function is reachable that way, use direct
  inclusion for narrowly scoped static helpers, and promote a static
  function when it meets the criteria under `Promoting static functions`_.
  Add new tests to both the CMake and Autotools builds.
- Reviewers should check the merge request's coverage report (see
  `Continuous integration`_) for the changed lines, and ask for further
  tests where those lines are not covered.

Where a function cannot reasonably be tested, for example because it
needs a resource unavailable to the test environment, say so in the merge
request description.
