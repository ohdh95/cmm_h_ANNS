"""Add an observation callback to a test-only copy of the unchanged search source."""
from pathlib import Path
import sys

source = Path(sys.argv[1]).read_text()
needle = 'full_retset.push_back(Neighbor(id, cur_expanded_dist, true));'
assert source.count(needle) >= 1
source = 'namespace diskann { void test_pipeline_distance(unsigned); }\n' + source
source = source.replace(needle, 'test_pipeline_distance(id);\n      ' + needle)
Path(sys.argv[2]).write_text(source)
