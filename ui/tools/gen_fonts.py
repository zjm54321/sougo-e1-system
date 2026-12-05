#!/usr/bin/env python3
"""Entry point for generating Wear OS 6 M3 Expressive CJK + official Material Symbols Rounded fonts."""
import os
import sys

UI_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, UI_DIR)
import gen_cjk_fonts  # noqa: E402

if __name__ == "__main__":
    sys.exit(gen_cjk_fonts.main())
