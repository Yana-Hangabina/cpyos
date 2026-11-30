"""Host gate suite.

A gate module may import a sibling by bare name (``from test_reading_ui_regressions import
method``), because some helpers are shared fixtures. That only resolves when this directory is
on ``sys.path``:

  * ``unittest discover -s scripts/tests`` puts it there itself;
  * ``python3 -m unittest scripts.tests.test_x`` imports this package first and does NOT.

So the package bootstrap does it, once, instead of every module carrying its own
``sys.path.insert``. Without it an import error makes a suite look red for a reason that has
nothing to do with what it tests -- which is how several of these suites were "failing".
"""

import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

