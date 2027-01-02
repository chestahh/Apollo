"""Three lines of settings help in a Custom Edition map's two-line box."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402


@pytest.mark.parametrize("control", [False, True])
def test_help_above_buttons(control):
    rows = read("port/linux/game/custom_edition_ui_rows.inl")
    code = rows[rows.index("#define PORT_ROW_TEXT_BASE"):rows.index("wchar_t const *ui_widget_port_spinner_string")]
    code += function(rows, "ui_widget_port_rows_bottom") + "\n" + function(rows, "ui_widget_port_description_bounds")
    if control:
        code = mutated(code, "if (lines < 3)", "if (lines <= 3)")
    status, output = run(build("ce_description", (("rows.inc", code),)), "help")
    assert status == (CHECK_FAILED if control else 0), output
