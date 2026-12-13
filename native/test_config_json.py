import json
from pathlib import Path
expected = json.loads(Path('default_config.json').read_text())
actual = json.loads(Path('normalized_config.json').read_text())
assert actual == expected, (actual.keys(), expected.keys())
print('native config serialization: matches Python defaults')
